# Lenano on the 24 GiB M5 Pro

**Design decision · 21 December 2026 · Single active sequence · arm64 macOS 27**

Build a standalone C++20 scheduler with a small Objective-C++ Metal boundary. Pin llama.cpp for the reference executable, tokenizer, GGUF reader, graph semantics, validated math and Metal kernels. Give Lenano ownership of all large allocations, expert addressing, I/O, command submission, state transactions and pacing. Keep the upstream tree clean. Put the few necessary instrumentation and graph changes in a versioned adapter or reproducible patch series.

The first release gate is an exact, measured, single-token path. Enable each optimization only after it passes the same output checks and improves paced throughput. The current evidence covers tensor metadata, source inspection, a successful upstream Metal build and synthetic hardware tests. Model-wide numerical parity, throughput and video coexistence still need end-to-end testing.

| Requirement | Design decision and feasibility boundary |
|---|---|
| 12–14 GB including 256K and draft state | Two plans reserve **11,797,069,824** or **13,762,363,392 bytes**, including overhead allowances. Admit by bytes and measure process footprint independently. |
| 30 committed tokens/s | At 11.65 GB/s, cold target reads alone take **80.33 ms/token**. Without speculation, 30 requires at least **58.505%** of target bytes avoided, before overhead and stalls. Measure actual reuse first. |
| 500 prompt tokens/s | Stream a bank once per **4,096-token** window. Cold target I/O needs **4.113 s** of the **8.192 s** budget. Short prompts, long histories and pacing can miss the target. |
| Exact output | Compare to a frozen execution of the same Heretic GGUF on this Mac, including precision, cache, dispatch and sampler settings. A different checkpoint or arithmetic order needs a separate qualification. |
| Smooth desktop and playback | Bound GPU work in flight, leave real gaps and validate with presented frames. Report paced performance. No Metal API reserves WindowServer a fixed percentage. |

## 1. Evidence, model contract and choice of core

### 1.1 Freeze the inputs

The audited artifact is [synthetic0x's MXFP4_MOE release](https://huggingface.co/synthetic0x/NemoChonk-Nano-95B-A7B-Heretic-GGUF/tree/94088afb2daffec819dabacb361a96c1e4bbcb08/MXFP4_MOE) at revision `94088afb2daffec819dabacb361a96c1e4bbcb08`. Require the [published hashes](https://huggingface.co/synthetic0x/NemoChonk-Nano-95B-A7B-Heretic-GGUF/blob/94088afb2daffec819dabacb361a96c1e4bbcb08/SHA256SUMS.txt) before packing. Compare the complete files locally in a separate packing pass. Header range reads established the following directory facts without reading weight data.

| Split | File bytes | Directory end, exclusive | Data begins | Tensors | SHA-256 from publisher |
|---|---:|---:|---:|---:|---|
| 00001 | 44,928,325,216 | 19,251,302 | 19,251,328 | 855 | `d6c682387ebdcec7df2e7b5bc19e1949bf217282da51a8d5955a0afd87f70aa9` |
| 00002 | 10,254,215,520 | 17,798 | 17,824 | 220 | `2f6f81587b3905b2f7aae23d52ca77183eb0455f08cfe9fb1d18611bd0335160` |

The 1,075 tensors comprise 531 F32, 72 F16, 414 Q8_0 and 58 MXFP4. Among them are F16 residual mix matrices, F32 routers and Q8_0 indexer projections. Read types from the directory. The [model card](https://huggingface.co/synthetic0x/NemoChonk-Nano-95B-A7B-Heretic-GGUF/blob/94088afb2daffec819dabacb361a96c1e4bbcb08/README.md) reports 91.80% top-1 agreement with its BF16-trunk baseline on one sample. Preserving all routed bits cannot undo trunk quantization. The architecture targets this exact GGUF. It makes no claim of bit identity with BF16 Heretic or the unmodified Mistral checkpoint.

The [source parameters](https://huggingface.co/synthetic0x/NemoChonk-Nano-95B-A7B-Heretic/blob/10de1c683c072e9aa50965cd629faad8e1e76a1c/params.json) describe 72 symbols. The [converter](../third_party/llama.cpp/conversion/nemochonk.py) groups them by `[M*][-E]?`. There are **40 target blocks and one reusable draft block**, with 32 GDP mixers, eight DSA mixers, four dense FFNs, 28 routed FFNs and eight mixer-only blocks in the target. Use these zero-based GGUF block IDs throughout.

```text
DSA            3  7 12 17 22 27 32 36
dense FFN      0  1 38 39
bank[0..27]    3  4  5  7  8  9 10 12 13 14 15 17 18 19 20 22 23 24 25 27 28 29 30 32 33 34 36 37
bank[28]      40   (MTP, DSA + MoE)
```

This distinguishes 14,336 target experts (47,915,728,896 bytes) from all **14,848** (49,627,004,928 bytes). Each bank has 512 two-matrix experts. A separate dense shared FFN and a 512-way router stay resident. The checkpoint has no third per-expert gate matrix. Input and output embeddings are untied. The 3,375,479,104-byte BF16 projector is a separate optional file.

### 1.2 Why this split

[PR 35028](https://github.com/ggml-org/llama.cpp/pull/35028) introduced the model and [PR 35052](https://github.com/ggml-org/llama.cpp/pull/35052) added the draft graph. The local checkout includes both. Pin [20dfac56581d693f902426bcc1bdf1e38a7283ac](https://github.com/ggml-org/llama.cpp/tree/20dfac56581d693f902426bcc1bdf1e38a7283ac) for the initial oracle. It additionally passes top-k row IDs into the attention builder. Do not mix traces from the earlier merge commits or the model card's build. Record the OS build, compiler, SDK, Metal library digest, graph flags and sampler with each trace.

| Path | Correctness and cost | Decision |
|---|---|---|
| Unchanged llama.cpp | Best reference. Its [MoE reader](../third_party/llama.cpp/src/llama-moe-cache.cpp) already supports Apple uncached reads, 2 MiB staging pieces, uploads and a mapped fallback. The general allocator and fallback do not enforce our byte budget or slot lifecycle. | Build and measure it separately. Keep it as a regression oracle. |
| Standalone scheduler with a pinned math adapter | Retains the validated graph, quant blocks, tokenization and kernels. One explicitly tested change in the first hot path maps selected expert IDs to shared buffer offsets. The schedule can issue the router early and enforce the cap. | **Ship this path.** Only specialize additional operations after comparing captures. |
| Fully independent implementation | Reimplements Tekken, wide streams, grouped routing, GDP replay, DSA, draft state and vision before providing a credible oracle. It has the same SSD lower bound. | Defer. A faster kernel can be added independently of the rest of the graph. |

Local design precedents under [qwen4-local/runtime](../../qwen4-local/runtime) are specific.

- [Strata stream.h](../../qwen4-local/runtime/strata-source/engine/metal/src/engine/stream.h) and [stream.cpp](../../qwen4-local/runtime/strata-source/engine/metal/src/engine/stream.cpp) separate dense loading, bank ordinals, urgent/prefetch queues, slot lookup and split miss completion. Reuse the scheduling concepts. Its Qwen gate/up/down packing and predicted next-layer router do not describe NemoChonk.
- [mtl_rt.mm](../../qwen4-local/runtime/strata-source/engine/metal/src/mtl_rt.mm) wraps shared storage and uses event cuts in `run_graph_seg`. [metal-cpp](../../qwen4-local/runtime/metal-cpp/Metal/MTLDevice.hpp) exposes the no-copy overload. Prefer ObjC++ with ARC against the installed SDK for Metal 4.1 interfaces. Avoid carrying two ownership systems through the scheduler.
- [moe_mm.metal](../../qwen4-local/runtime/strata-source/engine/metal/kernels/moe_mm.metal) demonstrates deterministic bucketing, tiled MPP and ordered combination. Retain the ordering idea, replace the activation and geometry. Preserve upstream MIT notices for any adapted code.
- The [platform benchmark](PLATFORM_AND_BENCH_SPEC.md) supplies useful timings. This specification governs the two-matrix format, decimal memory limits and acceptance tests. Tensor allocation success alone establishes neither GGUF layout compatibility nor accelerated arithmetic.

## 2. Numerical contract

Use [nemochonk.cpp](../third_party/llama.cpp/src/models/nemochonk.cpp), [llama-graph.cpp](../third_party/llama.cpp/src/llama-graph.cpp), [delta-net-base.cpp](../third_party/llama.cpp/src/models/delta-net-base.cpp) and the [Metal kernels](../third_party/llama.cpp/ggml/src/ggml-metal/kernels) at the pin as executable definitions. Bind one target sequence, one stream of committed positions and at most four pending target rows. Disable training, adapter injection, random routing, context shifting and KV disk offload.

1. **Wide residual.** Repeat the 3,072-wide token embedding into three streams. A read contracts the stream axis with its own learned vector then applies weighted RMSNorm, epsilon 1e-5. A write adds the learned write vector times the update to the learned 3×3 mix of the input streams. Use the converted weights as stored. Capture the two reads from the same pre-mixer state. Compute the shared FFN input only after the mixer write. Finish with the head read and output norm, save that hidden row for MTP and project to 262,144 FP32 logits as required.
2. **GDP.** Preserve converted update-major ordering. Concatenate Q, K, V widths 3,072, 9,216, 4,608. Save the last three raw rows for the four-tap causal depthwise convolution and apply SiLU to its output. Use upstream `build_gdn_l2_norm` on Q/K (RMS epsilon 1e-6/128, then scale by 1/√128). Compute sigmoid beta for three updates per head and log decay from stored A times softplus of alpha plus dt bias. Use 24 FP32 square 128×128 states, zero-pad 64-wide values. For each of three ordered updates, decay the state on the first only, evaluate the state/key dot, form beta times the value error and add its outer product with the key. Read the updated state with Q only on the last update, scale by 1/√128 and keep 64 outputs. Multiply by the SiLU gate, apply per-head RMSNorm, learned channel scale and output projection. Never count three updates as three committed tokens.
3. **DSA.** No rotary transform in this graph. Store one 256-wide K and V plus one 128-wide index key per position per attention block. Normalize the projected index key with LayerNorm and bias, and normalize the 3,072-wide input before the four 128-wide query projections, epsilon 1e-6. Multiply ReLU of each Q·K by its projected head weight scaled by 1/√512, sum in reference order, then apply the causal/padding mask. Match the reference's padded `get_n_kv()` test at 2,048. Always store index keys, including during dense attention. Above threshold use exactly the selected 2,048 cells, honoring masked entries. Attend with 16 query heads, one KV head and scale 1/16. The normal in-memory oracle uses a top-k mask. A compressed gather must preserve its cell order, tie behavior, mask, tile boundaries and reduction tree for strict parity.
4. **MoE.** Form router logits and the 3,072→768 latent projection from the shortcut. Select top ten by `sigmoid(logit) + exp_probs_b` in score space. Gather the **unbiased** sigmoid probabilities, divide by the sum clamped below at 2^-14 and then multiply by the stored F32 scale (~3.16). Match upstream tie handling. Compute up, `square(relu(16*tanh(x/16)))`, down. Multiply each 768-vector by its weight, sum slots 0 through 9 in router order, RMS-normalize the combined latent, project 768→3,072 and add to the shared FFN result. The shared and four dense FFNs use the same clamped activation. Preserve the reference's separate multiplications and additions. Disk arrival order never determines reduction order.
5. **Precision.** Freeze target K/V and index keys to ggml `f8_e4m3`, one byte per element with unit scale for this directory. Force Flash Attention and verify the backend actually accepts the head dimensions and cache types. Draft K/V use F16 because the original draft config disables FP8 KV. Upstream [hybrid index memory](../third_party/llama.cpp/src/llama-memory-hybrid-idx.cpp) inherits K's type, so the baseline draft index is also F16. This deliberate departure from the source FP8 draft index flag costs 32 MiB. A separate FP8 draft index needs an independently captured reference. In that profile the draft index drops to 33,554,432 bytes, leaving totals of 13,728,808,960 and 11,763,515,392 bytes. Never silently change to Q4, alter top-k or prune a target expert to fit.

## 3. Peak memory at 262,144 positions

GB is 10^9 bytes. MiB and GiB are powers of two. Limits include prompt, generated and image positions together. Do not allocate a second context or a second copy of shared Metal pages. For each resident group, sum each tensor's true ggml byte count rounded up to 256 bytes, then round the group to 16,384 bytes. Exclude all 58 routed tensors. Raw resident weights sum to **5,536,262,188** bytes. The four resident groups occupy **5,536,350,208** bytes after alignment.

| Allocation | Derivation | 14 GB profile, bytes | 12 GB profile, bytes |
|---|---|---:|---:|
| Target non-routed weights except embedding matrices | 990 tensors including head read and output norm | 3,736,354,816 | 3,736,354,816 |
| Token embedding | 262144 × 3072 × 34/32 | 855,638,016 | 855,638,016 |
| Output matrix | Same shape, distinct Q8_0 data | 855,638,016 | 855,638,016 |
| Draft non-routed weights | 25 tensors, shares both matrices | 88,719,360 | 88,719,360 |
| Target K and V | 8 × 262144 × 2 × 256 | 1,073,741,824 | 1,073,741,824 |
| Target index keys | 8 × 262144 × 128 | 268,435,456 | 268,435,456 |
| Draft K and V | 262144 × 2 × 256 × 2 | 268,435,456 | 268,435,456 |
| Draft index keys | 262144 × 128 × 2 | 67,108,864 | 67,108,864 |
| GDP state | 32 × 24 × 128² × 4 | 50,331,648 | 50,331,648 |
| Convolution history | 32 × 3 × 16896 × 4 | 6,488,064 | 6,488,064 |
| Four pending GDP and history snapshots | 4 × 56,819,712 | 227,278,848 | 227,278,848 |
| Shared scratch, all phases | 1,024 MiB | 1,073,741,824 | 1,073,741,824 |
| CPU data, tokenizer, metadata, I/O and logs | 256 MiB admission ceiling | 268,435,456 | 268,435,456 |
| Libraries, PSOs, driver, command pools, allocator overhead | 512 MiB allowance | 536,870,912 | 536,870,912 |
| Target hot slots | 1,120 or 532 × 3,342,336 | 3,743,416,320 | 1,778,122,752 |
| Draft hot slots | 64 × 3,342,336 | 213,909,504 | 213,909,504 |
| Streaming slots | 2 × 64 × 3,342,336 | 427,819,008 | 427,819,008 |
| **Total planned peak** | **Fixed 9,377,218,560 + 1,312 or 724 slots** | **13,762,363,392** | **11,797,069,824** |
| **Unassigned headroom** | **Excluded from allocations** | **237,636,608** | **202,930,176** |

**Scratch contract.** Reserve these disjoint maxima in MiB for a 4,096-row window. The two wide stream planes take 288, two normalized 3,072-wide planes 96, latents 12, ten ordered 768-wide expert results per token 120, shared output 48, route IDs/weights/logits and permutations 16, tiled GDP or DSA temporaries 256, expert tiles 128 and output/verification/transient I/O 60. These allocations total 1,024 MiB. The 60 MiB region can hold a 48 MiB hidden window or a 40 MiB image embedding stream plus a few logits rows. Consume image embeddings in order or place them in a freed normalized plane before needing the hidden window. Never allocate logits for all prompt tokens. Limit 4-row verification logits to 4 MiB. Reuse workspaces only after their last GPU fence.

**Admission.** Build tokenizer, PSOs and bounded worker pools before committing hot pages. Charge all anonymous pages, buffers, CPU object pools, trace rings, I/O crypto state and runtime overhead. Sample `TASK_VM_INFO.phys_footprint`, peak, compression, memory pressure and Metal allocation counters at startup, phase changes and every 100 ms. Reconcile aliases by allocation ID. A Metal buffer backed by an anonymous mapping counts once. Track system file cache separately. Treat the two overhead rows as estimates to check, never as guaranteed allocator limits. If either estimate is exceeded, surrender whole hot chunks before growing, preserving the stated headroom. Reject admission if the fixed plan cannot fit. On pressure, stop speculation, drain fences and retire hot chunks. Never silently reduce precision, drop history or swap to an unbounded allocation. A hard-cap excursion fails qualification.

**Vision.** Pause text, drain storage and GPU leases, release target and draft hot chunks, then load one image lazily through [mtmd Pixtral](../third_party/llama.cpp/tools/mtmd/models/pixtral.cpp). Reuse scratch and cap simultaneous projector weights at 512 MiB using layer-wise reads, including the patch merger. This bounds the image phase at **10,341,908,480 bytes** even with the two streaming banks reserved. Use tiled, non-causal vision attention and preserve two-dimensional positions, preprocessing, merge order and image markers. At 1,540/14 = 110 patches per side, 2×2 merging gives 3,025 embeddings plus separators. Budget by actual projected count. After projection, fence, release all mmproj buffers and file handles, drain autorelease pools, then restore text slots. Do this on errors too. Refuse an image that cannot fit. A stock loader which retains a second full mmproj copy fails admission.

## 4. Lenano Expert Slab (`.lnxp`) v1 binary format

One immutable file per source pair and layout. All fields are unsigned little-endian integers at **absolute byte offsets** unless specified. Encode field by field. No native structs, padding inferred from a compiler, variable-length tables, implicit endianness or compression. One page is 16,384 bytes. All reserved bytes must be zero.

### 4.1 Header, digest table and addressing

| Offset | Type | Required value or meaning |
|---:|---|---|
| 0 | byte[8] | Hex `4c 4e 58 50 0d 0a 1a 0a` |
| 8, 10 | u16, u16 | Major 1, minor 0 |
| 12 | u32 | Endian marker 0x01020304 |
| 16, 20 | u32, u32 | Header bytes 16,384 and alignment 16,384 |
| 24, 28 | u32, u32 | Layout 1 (canonical) or 2 (planar), flags 0 |
| 32, 36, 40, 44 | u32 × 4 | Target banks 28, total banks 29, experts per bank 512, top-k 10 |
| 48, 52, 56, 60 | u32 × 4 | Latent 768, hidden 4096, elements per block 32, bytes per block 17 |
| 64, 68 | u32, u32 | Matrix bytes 1,671,168 and expert bytes 3,342,336 |
| 72, 76 | u32, u32 | Record count 14,848 and digest bytes 32 |
| 80, 88 | u64, u64 | Digest table offset 16,384 and length 475,136 |
| 96, 104 | u64, u64 | Payload offset 491,520 and length 49,627,004,928 |
| 112, 120 | u64, u64 | Exact file length 49,627,496,448 and bank stride 1,711,276,032 |
| 128, 136 | u64, u64 | First and second source file lengths from §1 |
| 144, 176 | byte[32] each | Raw SHA-256 digests of the two source files, in split order |
| 208 | byte[32] | SHA-256 of the entire on-disk digest table |
| 240 | byte[32] | SHA-256 of the entire header page with only bytes 240–271 zeroed |
| 272 | u16[29] | Exact ordinal-to-GGUF block map in §1, including 40 last |
| 330–16,383 | bytes | Reserved zeros |

For ordinal `o < 29` and expert ID `e < 512`, use checked 64-bit arithmetic throughout.

```text
i         = 512*o + e
digest    = 16384 + 32*i                  # SHA-256 over this stored expert, raw 32 bytes
expert    = 491520 + 3342336*i
up        = expert
down      = expert + 1671168
end       = expert + 3342336              # exclusive
```

The digest area is exactly 29 pages. The payload starts on page 30. Each record occupies 204 pages and each matrix 102. Bank 28 starts at byte 47,916,220,416. Record 14,847 begins at 49,624,154,112. Its exclusive end equals the file length. There is no footer. A page index fits u32, a byte offset does not.

### 4.2 Matrix layouts

**Layout 1 is mandatory.** For block `b = bank[o]`, find `blk.b.ffn_up_exps.weight` with GGML dimensions [768,4096,512,1] and `blk.b.ffn_down_exps.weight` with [4096,768,512,1]. Allow omitted trailing ones. Require type 39 and 855,638,016 bytes per tensor. For each matrix independently, take `split.data_start + tensor.relative_offset + e*1671168`. Concatenate up then down unchanged. For example, split 1, block 3, expert 0 uses up at 2,997,094,592 and down at 2,116,754,624. Source tensors need not be adjacent or page aligned.

Rows are GGML input-width contiguous. Up has 4,096 rows of 408 bytes, down has 768 rows of 2,176 bytes. In each 17-byte block, byte 0 is E8M0 and bytes 1..16 are packed E2M1. Byte `1+j` holds element `j` in the low nibble and `j+16` in the high nibble. Use [dequantize_row_mxfp4](../third_party/llama.cpp/ggml/src/ggml-quants.c) for the value oracle, including scale corner cases. Alignment of a record does not imply alignment of every block.

**Layout 2 is optional and lossless.** Use only when a tested Metal 4.1 path wins. Each matrix starts with 1,572,864 packed data bytes then 98,304 scale bytes, respectively 96 and 6 pages. For flattened row-major block `j`, write its exponent at `matrix+1572864+j`. Decode its 32 integer nibble codes by layout 1, then store `code[2p] | (code[2p+1]<<4)` at `matrix+16*j+p`, for p=0..15. This permutation never touches floating-point values. Require an inverse byte-for-byte comparison, an explicit stride/plane probe and a device result test for both shapes. Reject an unsupported layout at load. Never reinterpret layout 1 as two separate MTLTensor planes. Keep one selected slab in production.

### 4.3 Packer and reader invariants

1. Open a regular, immutable source pair, verify split IDs, counts, boundaries, non-overlap, shapes, original names, architecture, digest and totals. Parse metadata using the pinned GGUF reader in no-allocation mode or bounded parser. Check bounds before multiplying sizes. Never instantiate weights through the default full-model loader. The only other runtime input for text is this source pair for metadata and dense spans. Read each dense tensor once into its final anonymous buffer, using page-rounded scratch for unaligned edges. If file and destination alignments differ, stream the whole span through bounded aligned scratch at load time. Do not retain source mappings.
2. Write an exclusive sibling temporary on the destination volume. Reserve space for 49,627,496,448 bytes plus bounded work files. Source plus one slab needs 104,810,037,184 bytes before mmproj. Set uncached I/O on source and destination, disable read-ahead for random reads. Process one up/down pair at a time in bounded tiles. Coalesce source spans where practical, trim alignment edges in packer scratch. Check every short read and write. Compute digests over stored records, then write table, then header last.
3. Flush, reopen, validate header/table and stream-verify all records against their respective source slices, inverting layout 2 when used. Publish via same-volume atomic rename into a new content-addressed name. Sync the parent directory where supported. Never replace a live slab in place. A cancelled pack leaves the prior version usable. Store the validated header digest and source identities with the deployment manifest.
4. On load validate magic/version, reserved bytes, all constants, header digest, table digest, source identity and exact `fstat` size before allocating the large pools. Cache the table in the CPU budget. In strict mode hash each cold record before publication and compare to its table entry. Benchmark this cost separately and include it in production throughput. A miss with a corrupt digest, truncated file or I/O error invalidates the transaction. No stale slot, zero-fill, unverified fallback or cached file mapping may supply output.

## 5. Direct reads and exact shortcut overlap

### 5.1 Storage path and ownership

The runtime opens one read-only close-on-exec fd per file, checks `fcntl(fd,F_NOCACHE,1)` and `fcntl(fd,F_RDAHEAD,0)` before data reads and fails the strict storage profile if either fails. Do not use `F_RDADVISE`, stdio read-ahead, file-backed mmap for the weights or a second dispatch_io buffer. On this Mac the companion experiment found cache growth with read advice. See Apple's [fcntl contract](https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/fcntl.2.html).

Map anonymous page-aligned regions, pre-touch, and wrap each exactly once with [newBufferWithBytesNoCopy](https://developer.apple.com/documentation/metal/mtldevice/makebuffer(bytesnocopy:length:options:deallocator:)) and shared storage. Check pointer identity, page alignment, actual page size, `maxBufferLength` and ownership. Group the hot pool into releasable chunks up to 64 slots each, including an exact-sized final chunk. Use two 64-slot streaming buffers. Keep each slot within a single buffer. Use byte offsets of type `ulong` in shaders or a checked page offset and buffer index. Bind only the chunks a pass uses, via an argument buffer with declared resources/residency or grouped dispatches. Respect device binding limits.

A worker calls `pread(fd,slotBase,3342336,expertOffset)` directly. Retry EINTR, advance on aligned short reads, and on an unaligned short read invalidate the partial record and retry the whole aligned record with a bounded retry count. EOF, repeated short reads or EIO fail the request. No CPU copy or GPU upload lies between a successful read into a slot and its expert kernel. Cache admission reads into the eventual hot slot or exchanges metadata ownership between equal slots. Keep streaming-bank capacity invariant.

**Guarantee boundary.** A cache pin is an eviction lease. A Metal residency set controls resource availability for GPU execution. Neither proves OS page wiring. If physical wiring is required, offer checked `mlock` on a small in-flight pool only, account those same pages once and report failure explicitly. Do not wire multi-GB pools by default. Darwin does not attest physical DMA paths or absolute zero global file cache from this API. The testable promises are zero application staging copies, uncached descriptors and no sustained evidence of model-sized cache growth.

A local synthetic smoke test on Mac17,9, macOS 27 build 26A428, Xcode 27.0, used 256 shuffled records, three scans, eight anonymous slots and a Metal blit of all 1,632 page markers after refill. Visibility passed. The small-file rates were 6.75/12.08/14.05 GB/s at queue depth 1/4/8. The device reported unified memory, 14,302,248,960 bytes maximum per buffer and 21,474,836,480 bytes recommended working set. These are device reports and short tests. Plan against **11.65 decimal GB/s** until full-slab concurrent measurements replace it.

### 5.2 Queues and synchronization

- Start eight persistent workers with a shared depth limiter. Sweep total depths 1, 2, 4, 6, 8 and 10 using the [local bench](../bench/nvme_expert_bench.cpp) and real traces. Favor four workers for small miss sets and eight for larger sets if tails agree. Multiple software queues share one SSD and one byte budget.
- Use three bounded queues, priority 0 for current target/verification misses, 1 for confirmed next work and required draft rows, 2 for predictions. During prefill the current wave is priority 0 and its successor priority 1. At most two low-priority reads in flight, only with idle demand credits. Promote an existing read on a demand hit. Stop admitting predictions immediately on pressure. Sort by offset within equal deadlines, never delay a demand to fill a batch.
- Key a slot by `(modelDigest,layout,bank,expert,generation)`. State advances from FREE to RESERVED, READING, CHECKING, READY, then RETIRING and FREE. Attach independent I/O owner, waiter and GPU-reader counts. Set READY with release semantics only after all pieces and integrity checks succeed. The scheduler acquires that state, writes an immutable per-dispatch binding list, then commits. Retain the list, buffers and slot references through the last GPU completion. Reuse requires zero owners/readers and a new generation. Cancellation drops waiters, drains issued reads and quarantines stale completions.
- A single submission thread owns the Metal queue. Use monotonically increasing shared-event values with a dedicated listener or a small router command buffer completion. Callbacks enqueue tickets and return. Never block a Metal callback on SSD work. Prefer a new gated submission to encoding an indefinite wait inside an already committed buffer. Bound dispatch tickets and apply backpressure upstream.

### 5.3 The dependency that creates lookahead

For a target MoE block, let S₀ be the three incoming streams. Schedule the two consumers in this order.

```text
GPU   S₀ → shortcut read → router/top10 → signal IDs ──→ latent down ────┐
GPU   S₀ → attention read → GDP or DSA → write S₁ → shared FFN ───────┤
CPU                         acquire IDs → pin hits → read misses       │
GPU                                     ready experts → rank outputs ─┤
GPU                             ordered sum → norm → latent up → add shared
GPU                                              FFN write on S₁ → S₂
```

This is exact **same-block** prefetch. Both router and latent branch depend only on S₀. The shared FFN depends on S₁. The next block's exact router needs S₂. An earlier guess for that block is a cancellable I/O hint, never a substitute for its decision. Keep S₀ alive until all consumers have read it. Put the ID signal before the expensive mixer. Encode independent mixer work immediately, even while the host listener is pending. Run hits or ready subsets before late misses when there is profitable independent work. Join using the original token and top-k rank.

Define the uncovered stall as `max(0, last_required_ready - independent_work_end)`, measured on one clock, with router notification, queue wait and digest cost included. A ten-miss block transfers 33,423,360 bytes, **2.869 ms** at the planning rate. Five misses take **1.434 ms**. The companion benchmark observed 2.577/2.793 ms p50/p95 for ten cold reads on eight workers. These are batch latencies. Zero added wait is possible only when the independent region actually covers that batch. Log exposed wait by GDP vs DSA and bank. Overlap never cancels physical bytes.

## 6. Adaptive cache and the cost of a miss

Start the 14 GB target pool at 40 slots per bank and the 12 GB pool at 19. Give each bank a floor of eight and a ceiling of 128, subject to the global total. Keep the 64 draft slots isolated while MTP is enabled. The 128 transient slots guarantee progress even if all hot entries are leased. Reserve at least 40 transient slots for one four-row target union during decode. Do not retain streaming data as unaccounted hot capacity.

- Maintain an exact small array for each of the 14,848 keys. Track saturating frequency, last committed use, short FIFO membership, ghost metadata, prompt pin expiry and outstanding leases. Decay by halving every 128 committed tokens. Count accepted references only in the demand profile. Maintain separate speculation and prefill counters.
- Prefill scans rapidly touch entire banks. Update a prompt histogram weighted toward the most recent 512 rows. In the last window retain the top quarter of each bank's quota for 64 decode tokens, then decay normally. Break equal counts deterministically by expert ID. An expiring policy pin can be surrendered under pressure. A GPU lease cannot.
- Use a small probationary FIFO (~10% of each quota, at least one), a protected main FIFO and ghost IDs without payload. New one-off misses bypass to transient storage when their decayed count is below the available victim. Promote on a second use or ghost hit. Age main entries on eviction scans. If every victim is pinned, bypass. Never hold a storage worker waiting for a GPU eviction.
- Every 64 committed tokens estimate the next slot's value from the sorted per-bank count histogram times the observed marginal exposed miss cost. Reassign at most eight unleased slots per epoch from low marginal value to high, requiring a 10% improvement to prevent churn. Enforce floors and global sums. Reset policy on model change. No prompt-derived data persists by default.

Let B = 3,342,336, R = effective cold bytes/s **including validation**, and h = demanded target references already resident before prefetch divided by 280. For one target row, zero wasted reads and no draft, the I/O ceiling is `R / (280 B (1-h))`. The table uses 11.65×10⁹ bytes/s and continuous amortized misses. These are sensitivity calculations, not observed model hit rates.

| Assumed h | Reads/token | MB/token | I/O ms/token | I/O-only tokens/s |
|---:|---:|---:|---:|---:|
| 0% | 280 | 935.854 | 80.33 | 12.45 |
| 7.8125% | 258.125 | 862.740 | 74.05 | 13.50 |
| 40% | 168 | 561.512 | 48.20 | 20.75 |
| 50% | 140 | 467.927 | 40.17 | 24.90 |
| 60% | 112 | 374.342 | 32.13 | 31.12 |
| 70% | 84 | 280.756 | 24.10 | 41.50 |
| 80% | 56 | 187.171 | 16.07 | 62.24 |

An independent uniform top ten gives exactly 40/512 or 19/512 = 3.71094% expected hot coverage in the two plans. Actual locality must be much stronger. At 30 tokens/s the budget is 388,333,333.33 bytes or **116.186** expert reads per committed token. With 5 ms of non-overlapped overhead the 60% case falls to **26.93 tokens/s**. At 9 GB/s even perfect overlap requires 67.94% reuse. At 12.47 GB/s it requires 55.58%. Count wasted prefetch bytes, repeated reads and digest stalls. Do not count an on-time prefetch as saved disk traffic.

**Measure before tuning.** Trace `sequence, position, bank, ordered IDs, draft/target, accepted prefix, issue/ready/use times` without prompt text. Replay held-out prose, code, math, multilingual and topic shifts in order. Compare uniform quotas, LRU, static training LFU, adaptive admission and a hindsight oracle. Report micro-averaged hits, misses by bank, useful/late/wasted prefetch, physical bytes per committed token, stall p50/p95/p99 and a per-prompt distribution. Compute the best fixed-cache bound by sorting counts on the evaluation trace, label it hindsight and never train the measured policy on future tokens.

## 7. MTP depth three under SSD constraints

The [draft driver](../third_party/llama.cpp/common/speculative.cpp) and `build_mtp` reuse block 40. The head has separate attention and index storage, no GDP, and shares embedding and output weights. Depth is the number of proposed tokens, not the number of banks.

1. **Catch up.** Pair target hidden row hₚ with token or image embedding xₚ₊₁ at draft position p+1. Match the reference's first-row initialization and carry the last hidden row across windows. Normalize embedding and hidden separately, concatenate in that order, project 6,144→3,072. Compute the draft K, V and index from its normalized input. For accepted history, test a cache-only path that ends here. This single draft layer has no downstream KV consumer of its MoE output. When proposal logits and draft hidden are unnecessary, those expert reads can be eliminated if every stored byte and future draft output matches full catch-up.
2. **Draft.** Start from the next target-sampled token x₀ and the last committed hidden row. The next step uses the previous draft hidden and candidate. Block 40 has a verified pre-expert norm tensor, so route from its projected pre-attention input while DSA runs. The shared FFN consumes the post-attention residual. Use exact ten-way routing whenever the head runs. Start at k=1. Before issuing a draft bank miss, compare its actual cold IDs with the draft budget. If too expensive, abandon that proposal and its uncommitted state, keep any earlier complete proposals and verify them. Never mask a cold ID and silently renormalize.
3. **Verify.** Process the causal rows `[x₀, d₁, …, dₖ]` in one target sweep. Each bank routes all live rows from its own incoming streams. Union IDs only within this bank, preserving per-row ranks and weights. Load every missing distinct ID once, apply each matrix to its assigned rows and scatter to ordered outputs. Across 1–4 rows each bank needs 10–40 IDs. Allow low-priority hints only within spare queue credits. A union cap controls *new proposals* and optional reads. Once verification starts, either split mandatory work into waves or discard the entire uncommitted suffix and restart with a shorter exact prefix. Never truncate a verification set.
4. **Accept without sampler drift.** For deterministic equivalence, sample once from each target row in serial order using the ordinary sampler, grammar, penalties and RNG stream. Accept a proposed token exactly when it equals the sampled target token. At first mismatch emit the target token and stop. If all match, sample the bonus from the last row. Draft uses a separate RNG. This coupled check reproduces the serial random stream if target logits match. A probabilistic p/q acceptance policy would require a separately qualified distributional mode. Respect EOS, stop strings, output limit and remaining positions before consuming another draw.
5. **Commit.** Keep the original GDP and convolution state plus one post-token snapshot per tentative row, taken after its third GDP update. Append tentative K, V and index rows beyond the committed cursor only. With `a` accepted proposals, publish target state after `1+a` input rows, truncate later KV/index rows, restore the corresponding hidden row and update sampler state only through actual emitted tokens. The correction or bonus becomes the next x₀ and is not yet a cached input. Discard provisional draft rows and rebuild accepted draft history from verified hidden rows. A failed command or cancellation restores all cursors, sampler, grammar and pending token together. At the context boundary shrink k before allocating. Never wrap the cache.
6. **Adapt.** Measure k=0,1,2,3 separately. A k=0 round can keep the cheap draft cache-only path current. If skipped, require a valid catch-up before re-enabling. Maintain EWMAs per context range of prefix survival `P(A≥j)`, cold union sizes, draft misses, rollback, output projection and wall time. Pick the largest measured improvement in `(1 + Σ P(A≥j)) / round_seconds`, requiring 5% improvement over k=0 for two successive 32-round windows. Back off immediately on pressure, deadline overruns or degradation. Use measured per-bank overlap rather than multiplying the single-token rate by four.

For a round with m=k+1 target rows, let U be total distinct cold target pairs summed across banks, D draft reads including catch-up and W other wasted read equivalents. The necessary storage condition is

```text
E[U + D + W] ≤ R × (1 + Σⱼ₌₁..ₖ P(A≥j)) / (30 B)
```

With independent uniform rows, the expected unfiltered union is `28×512×(1−(502/512)^m)`. For m=4 that is 1,087.61 experts, or 1,002.64 cold with 40 fixed hot IDs per bank. Even at a hypothetical conditional acceptance of 0.8 each step, expected progress is only 2.952 tokens and the read budget is **342.98** per round. If the first target row misses 112 and each extra row adds 56 new cold IDs, plus 15 draft reads, the round costs 295 reads and has a 34.88 tokens/s I/O ceiling. With 112 new misses per additional row it costs 463 and tops out at 22.22. Include three serial reads of the 855,638,016-byte output matrix for three full draft logits in the compute model. Only enable MTP where the end-to-end result wins.

## 8. Layer-wise prefill

Process prompt windows in sequence. Within one window finish all rows of a block before advancing the residual planes to the next block. The SSD reuse window is **4,096** rows. GPU microbatches are much smaller. Running the whole network once per microbatch would reread nearly every bank.

1. Embed the window and initialize three F32 residual streams. Route a whole bank in 64–256-row tiles, retaining per-row IDs, ranks and latents. Build a stable histogram, exclusive scan and list of (token, rank) for each expert. The union is at most 512 IDs. Freeze the hot roster for the bank while streaming.
2. Execute GDP in chronological tiles of 32–128 real tokens per dispatch with three ordered updates per token. Carry the final convolution history and state into the next tile and window. Start with the recurrent kernel. A mathematically equivalent chunk scan or rectangular 128×64 optimization may change floating-point results and must pass the same bit tests.
3. For attention, append only legal rows and use global causal positions. Process at most 32 queries at once against key tiles of 4,096. A full 32×262144 F32 score slab would take 32 MiB. Prefer tile-local partial top-k followed by a stable merge with the oracle comparator, then masked attention over selected rows. Preserve padding behavior and tie order. No dense context-squared buffer. If sparse gather changes reductions, retain the tiled reference mask path in strict mode.
4. Read sorted cold runs into alternating 64-slot banks while the other bank executes. A wave is at most 213,909,504 bytes. Split adjacent reads at 4–8 records to avoid head-of-line blocking, or use single records when faster. Do not read through hot holes by default. Overlap the first wave with the mixer and shared branch. Compute tiled grouped up/activation/down, write directly into the 120 MiB ordered result plane, then retire the wave. Even if one expert receives all rows, tile its assignments. Never form `4096 × 10 × 4096` hidden activations for a whole window.
5. Finish the rank-ordered combination and residual write, then release the old plane. At the head, retain the required hidden rows, perform draft catch-up and project only the last prompt row unless scoring is requested. Preserve committed history between windows. Long prompts may balance the last two windows to avoid a tiny final pass, subject to matching the reference batch policy.

| Window | Cold 28-bank I/O ceiling, tokens/s | Cold 29-bank ceiling with full draft catch-up |
|---:|---:|---:|
| 512 | 124.49 | 120.19 |
| 1,024 | 248.97 | 240.39 |
| 2,048 | 497.94 | 480.77 |
| 3,072 | 746.91 | 721.16 |
| 4,096 | 995.88 | 961.54 |

These use full-bank visits, 11.65 GB/s and zero compute cost. Sparse unions or already-hot hits reduce bytes. A cold full sweep requires at least 2,057 target rows or 2,130 rows with draft for 500 tokens/s. At 4,096 rows the target needs average storage service of 5.849 GB/s including stalls. The 8.192 s deadline leaves 4.079 s for non-overlapped work. A full 256K ingestion test has 64 windows and a 524.288 s end-to-end budget. It leaves no room for generation. Use a shorter prompt for the final decode test. Verify short, first, middle and last windows independently.

**Compute check.** Routed up/down alone costs 3.523 GFLOP per target row counting multiply-add as two operations. At full history, index-key dot products add approximately 2.147 GFLOP and selected QK/AV another 0.268 GFLOP before dense projections, GDP, gating, top-k and memory traffic. A naive separate 256 MiB target index scan for every query would read 134.22 GB/s at 500 rows/s. Reuse key tiles across queries. Measure sustained prompt throughput including state writes, hash checks, pacing, draft catch-up and tails. A universal 500 tokens/s guarantee cannot be derived from the SSD measurement.

## 9. Metal kernels and pacing

### 9.1 Dispatch by work shape

- For decode and small per-expert row counts, adapt the upstream [MXFP4 matrix-vector kernel](../third_party/llama.cpp/ggml/src/ggml-metal/kernels/mul_mv.metal). Change address calculation only. Preserve packed loads, FP32 accumulator order, lane reduction, scale handling and output rank. Compare every lane to the original `mul_mat_id` on identical tiles.
- For prefill compare the existing [grouped matrix kernel](../third_party/llama.cpp/ggml/src/ggml-metal/kernels/mul_mm.metal) with `mpp::tensor_ops::matmul2d`. Start with 32×32 or 64×32 output tiles, K=32, four SIMD groups, decoded operands in threadgroup memory and FP32 accumulation. Account for all stages against the measured 32 KiB threadgroup limit. Select by actual assignments per expert, padding waste and timing. Never expand a full bank into half precision.
- On this machine probe `MTLLanguageVersion4_1`, tensor data and UE8M0 scale attachments, explicit strides [1,K], scale factors [32,1], both real matrix shapes and the actual operation. The SDK describes [packed formats](https://developer.apple.com/metal/Metal-Shading-Language-Specification.pdf) and [MPP acceleration](https://developer.apple.com/videos/play/wwdc2026/330/). They do not prove native execution of a particular mixed-type matmul. Test layout 2 and a cooperative tile decode separately. Capture pipeline creation errors, counter evidence where available, wall time and exact output. If either fails, keep layout 1 and the qualified kernel.
- At 256K, a simple one-pass traffic estimate for target non-embedding weights, output, routed experts, index keys and selected KV is about 5.80 GB per serial token. At 30 tokens/s and 75% duty this implies about 232 GB/s during GPU work before intermediate traffic, repeated loads and draft logits. Compare against the [307 GB/s device specification](https://www.apple.com/macbook-pro/liquid-retina-xdr-display/specs/) and the platform's 258–281 GB/s read-only test. Neither is guaranteed application bandwidth. Batch verification can amortize large matrices only if it preserves serial arithmetic.

### 9.2 Interactive governor

Use one compute queue and at most two short command buffers in flight, one during video contention. Start with standard Metal command buffers and [completion timestamps](https://developer.apple.com/documentation/metal/mtlcommandbuffer/gpustarttime). The alternative Metal 4 queue needs explicit allocator lifetimes, resource dependencies, residency and [commit feedback](https://developer.apple.com/documentation/metal/mtl4commitfeedback). Never assume identical synchronization APIs.

1. Target 0.5–1 ms per GPU submission at 120 Hz, up to 2 ms at 60 Hz. Split by expert groups, vocabulary ranges, query tiles or independent head groups. A single kernel longer than the target needs smaller tiles. A split after that kernel cannot recover a missed frame. Preserve each element's reduction order.
2. Use a sliding 50 ms duty budget. Track the union of completed GPU intervals plus predicted time reserved for in-flight work. Update cost EWMA by kernel and shape. Before a commit, charge the predicted interval. If over budget, resume at the next expiry using a non-spinning timer in 100–500 µs increments. Credit real I/O gaps. Never inject an extra sleep for time already idle. Queue delay and event stalls are separate metrics.
3. Start at 75% Lenano duty in interactive mode and 65% with video. Back off by ten percentage points on consecutive missed display deadlines, elevated queue latency, unexpected utilization above 90%, thermal pressure or reported playback drops. Floor 40%, then pause new work if pressure persists. Recover two points after each clean two-second interval. Use a conservative fallback if counters disappear. Disable pacing only in an explicitly labeled diagnostic run.
4. CPU QoS is a scheduling hint. Use normal/user-initiated for short coordination, default for demanded I/O and utility for background verification and hints. No realtime priority, private GPU scheduling APIs, core pinning assumption or busy spin. Keep listener work short. Optional IOKit `PerformanceStatistics` sampling at 10–20 Hz is advisory and system-wide. Lenano's timestamp duty does not measure total GPU utilization.
5. Validate at native refresh with a controlled local 4K60 VideoToolbox playback workload and a repeatable scrolling/compositing workload. Compare idle playback and three ten-minute runs each of prefill, decode and mixed work. Collect presented vs scheduled frames, late and dropped frames, display interval p99, command duration p99, queue delay, GPU counters where available, thermal state, resets and paced tokens/s. Require zero additional drops against a clean baseline, no extra missed presentation deadlines or resets and no sustained 99% utilization. An already overloaded baseline invalidates the run. Prefer video smoothness if a throughput target conflicts and publish the measured shortfall.

## 10. Implementation sequence and ownership

All paths below are relative to `/Users/padin/Developer/Lenano`. These are proposed deliverables. The existing upstream checkout, platform benchmark and GGUF inspection tool are inputs. Freeze the ABI, numerical profile and trace schema before concurrent work. The estimates assume three implementation lanes and exclude unknown device regressions or model acquisition.

| Owner | Files | Contract and first test |
|---|---|---|
| Astra, integration | `CMakeLists.txt`, `cmake/Upstream.cmake`, `include/lenano/{config,plan,trace}.hpp` | Require arm64, C++20 and OBJCXX ARC. Pin upstream SHA and compile Metal offline. Export immutable model plan, memory ledger and versioned binary trace. |
| Opus 5.5, oracle | `src/reference/{oracle,trace_hooks}.cpp`, `patches/llama/series`, `tests/parity/compare.py` | Produce per-node captures via ggml callbacks, named cache/state snapshots and first-difference reports. Ensure captures do not silently disable fusion. Compare instrumented and untouched final logits. |
| Opus 5.5, ingestion | `src/model/{gguf_manifest,tokenizer,weights}.cpp`, `tools/lnxp_pack.cpp`, `include/lenano/lnxp.hpp` | Validate the 1,075 directory entries, template, exact counts, digests and both format round-trips. Keep the existing [header utility](../tools/gguf_remote_header.py) for metadata audits. |
| Gemini 4 Neon, storage | `src/io/{direct_file,read_pool,slab}.cpp`, `src/metal/shared_arena.mm`, `tests/io_faults.cpp` | Aligned spans, deadline queues, generation leases, digest checks and fenced reuse. Inject truncation, EINTR, bad hashes, cancellation and reordered completions. |
| Astra, scheduling | `src/runtime/{session,block_plan,cache,prefill,decode}.cpp`, `bench/replay.cpp` | Explicit dependencies, admission and phase lifetimes. Replay deterministic traces and assert no missing or duplicate target ranks. |
| Gemini 4 Neon, GPU | `src/metal/{device,submit,governor}.mm`, `metal/{slot_gemv,grouped_mxfp4,route_scatter}.metal` | Start with the address-only substitution. Add grouped MPP, clock calibration and frame pacing behind capability and trace gates. |
| Opus 5.5, graph | `src/graph/{ggml_adapter,wide,gdp,dsa,moe}.cpp`, `metal/{gdp_step,index_topk}.metal` | Keep one operation-oriented interface. Reuse upstream building blocks before specializing. Validate each stage and all cache formats. |
| Astra, transactions | `src/runtime/{mtp,checkpoint,sampler}.cpp`, `tests/rollback.cpp` | Commit/abort over both contexts, all rejection positions, grammar and RNG continuation, exact cache-only catch-up. |
| Opus 5.5, vision | `src/vision/pixtral.cpp`, `tests/vision.cpp` | Lazy, layer-streamed mtmd integration. Compare embeddings and image tokens. Verify release after success, cancellation and failure. |
| Astra and Gemini 4 Neon, qualification | `apps/{lenano,bench}.cpp`, `bench/{coexistence.mm,report.py}`, `tests/{budget,slab,trace}.cpp` | Emit raw timings, model and build IDs, memory peaks, slot counts, stalls, acceptance and playback evidence. Keep benchmark runs reproducible and single-sequence. |

**Adapter boundary.** Use a metadata-only model plan and external dense tensor views. Keep routed tensor descriptors for shape validation, never allocate their 49.6 GB. Split the graph at selected IDs and weights, replace just the two routed `mul_mat_id` operations with slot-aware dispatches, and rejoin at the ordered result. For the first baseline use separate small ggml graphs over the real selected rows with compact ID remapping and the original kernel configuration. Bind the original GGUF strides and zero-copy per-expert views where supported. If compacting changes kernel choice, force the reference variant or use the address-only Metal adaptation. Do not feed placeholder full tensors to an allocator which might repack them. Load only one vocabulary and share both embedding matrices. No CPU fallback that reads whole expert banks through mmap in the production process.

```cpp
// Proposed cross-lane boundary. A Ticket owns leases until GPU completion.
Plan audit(const SplitSet&, Budget);
Ticket request(Bank, std::span<const RankedID>, Priority, Epoch);
void encode_ready(Ticket&, RowRange, OrderedOutputs&, CompletionFence);
void commit_prefix(Transaction&, unsigned kept_input_rows);
void abort(Transaction&);
```

**Critical path.** Allow 2–4 engineering days for a frozen oracle, slab round-trip and trace capture, 5–10 further days for bounded serial text and 256K state tests, then 1–2 weeks for grouped prefill, DSA profiling, MTP and governor work. Reserve another 1–2 weeks for vision, stress tests and tuning. This is roughly 4–7 elapsed engineering weeks with overlapping lanes. A failed equality gate extends that schedule. The first useful performance decision comes from route replay before optimizing kernels.

### 10.1 Reproducible reference build

The following targets configured and compiled with AppleClang 21 and Metal on the target machine in a separate build directory. These commands do not fetch a model.

```sh
cd /Users/padin/Developer/Lenano
test "$(git -C third_party/llama.cpp rev-parse HEAD)" = 20dfac56581d693f902426bcc1bdf1e38a7283ac || exit 1
cmake -S third_party/llama.cpp -B build/oracle -DCMAKE_BUILD_TYPE=Release \
  -DGGML_METAL=ON -DGGML_METAL_EMBED_LIBRARY=ON -DLLAMA_BUILD_COMMON=ON \
  -DLLAMA_BUILD_TOOLS=ON -DLLAMA_BUILD_SERVER=OFF -DLLAMA_BUILD_TESTS=OFF \
  -DLLAMA_BUILD_EXAMPLES=OFF -DLLAMA_BUILD_APP=OFF
cmake --build build/oracle -j 4 --target llama-completion llama-bench mtmd
build/oracle/bin/llama-completion --version
```

Build the oracle outside the Lenano process. After the approved model files have been verified, start the **reference** with one sequence, small context, explicit GPU offload for the trunk, CPU-backed routed tensors, `--moe-cache-mib 1024 --moe-cache-cpu-share 0`, `-fa on -ctk f8_e4m3 -ctv f8_e4m3`, no warmup and a fixed seed. Confirm actual placement, arithmetic and accepted options from logs. A CPU expert path can produce different bits. If the stock loader cannot run inside the machine's safe working set, capture identical per-block reference graphs from raw GGUF slices with the upstream Metal kernels and a bounded loader. Label such evidence as per-block until an independent full reference has run. Never compare two executions of the same modified kernel as the sole oracle.

### 10.2 Qualification and stop conditions

| Gate | Required evidence |
|---|---|
| G0 — ingestion | Compare both full publisher hashes. Audit every tensor and inverse-compare all 14,848 packed records. Test last slot, 4 GiB crossings, wrong ordinal, swapped halves, altered scales, digest corruption and arithmetic overflow. |
| G1 — arithmetic | Freeze input IDs, prompt template, positions, cache dtypes, fast-math and fusion flags, backend placement, microbatch sizes and RNG. Compare raw bits of selected IDs/weights, expert partials, wide streams, convolution history, GDP state, index scores and ties, K/V/index bytes, hidden rows and complete F32 logits. Trace a deterministic subset first, then all rows for the golden suite. Report first differing index and hex bits. NaNs fail. |
| G2 — text | Run teacher-forced and free-running tests, greedy and seeded sampling. Compare serial, streamed, cache-empty/full, delayed and reordered I/O. Include 1, 2, 31/32/33, 2,047/2,048/2,049, 4,095/4,096/4,097, 32K, 128K, 262,143 and 262,144 positions. Include the last legal token and an overflow request. Verify prompt splits and resume. |
| G3 — speculation | Force rejection at every proposal index, all accepted, EOS and cancellation. Compare committed state and next 32 continuation rows against serial. Test stale draft completions and crossing the 2,048 boundary. Batched GEMM and serial GEMV can differ. If verification cannot match serial bits, use a serial-equivalent kernel or disable MTP in exact mode. |
| G4 — memory and storage | Run both plans at maximum context, including image enter/exit. Sample high-water footprint, system memory pressure, compression, swap delta, per-process disk read counters, external pages and slot occupancy. Repeat shuffled scans exceeding RAM, compare against a cached control and a no-load baseline. Require no budget excursion, no attributable swap and no persistent model-sized cache increase. Investigate missing physical reads or sustained cache growth. Global counters alone cannot prove zero cached bytes. |
| G5 — speed and UI | Publish cold/warm results per prompt class and context, at least five timed runs per case and long thermal runs. Include tokenization separately, first-token latency, prompt ingestion, committed decode tokens/s, bytes/commit, verification rejects, p50/p95/p99 gaps, GPU duty and the §9 playback tests. Label unpaced diagnostic numbers. No draft or discarded token counts toward output. |

Use byte equality for the strict profile. Report top-1 agreement, maximum absolute deviation, ULP and KL only as diagnostics for a failed or separately named experimental profile. A finite suite supports a statement of equality on the recorded cases. It cannot certify all prompts or different compiler/device revisions. If any acceptance gate fails, retain the last qualified path, publish the failed constraint and measured bottleneck, and avoid lowering model quality to hit a throughput number.
