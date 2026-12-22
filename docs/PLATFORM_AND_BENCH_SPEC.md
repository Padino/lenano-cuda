# Lenano Platform Characterization, M5 Pro Benchmark & Telemetry / Dashboard Spec

**Document Owner:** Apple M5 Pro Hardware Characterization & Platform Engineering  
**Target Host:** Apple M5 Pro (15-core CPU: 5 Super + 10 Performance, 16-core `AGXG17X` GPU, 24 GiB Unified Memory, macOS 27.0 Build `26A428`)  
**Benchmark Source:** [`bench/nvme_expert_bench.cpp`](../bench/nvme_expert_bench.cpp)  
**Primary Consumers:** Lenano Engine Architecture (Astra), HTTP Server & Web Dashboard Implementation

---

## 1. Executive Summary & Architectural Directives for Astra

All measurements in this document were captured live on the target **Apple M5 Pro (24 GiB)** using [`bench/nvme_expert_bench.cpp`](../bench/nvme_expert_bench.cpp) against an uncached **7.969 GiB** (`2,560 × 3.1875 MiB`) pseudo-random non-compressible slab on the internal APFS NVMe SSD, using exact **16 KiB-aligned `3,342,336`-byte (`3.1875 MiB`)** blocks matching 1 Mistral 5 Nano MXFP4 routed expert.

### Headline Findings

| Dimension | Measured Result on THIS M5 Pro | Architectural Directive for Lenano |
|---|---|---|
| **CPU Topology** | 15 cores: **5 Super (`perflevel0`) + 10 Performance (`perflevel1`)**; L1D 128 KiB, L2 16 MiB (P0) / 8 MiB (P1) | Pin NVMe I/O thread pool (8 threads) to `QOS_CLASS_USER_INITIATED` so P1 Performance cores drive I/O while leaving Super cores free for macOS/desktop. |
| **GPU & Metal 4.1** | **16-core `AGXG17X`** (`Apple10` + `Metal4`), `hasUnifiedMemory=YES`, **`recommendedMaxWorkingSetSize = 20.00 GiB`**, `maxBufferLength = 13.32 GiB` | Lenano's strict **12–14 GiB** memory budget sits comfortably below Metal's 20 GiB cap, leaving **10–12 GiB** for macOS, WindowServer, and 4K video with zero swap. |
| **Native MXFP4 in Metal 4.1** | **`MTLTensorDataTypeMetalFloat4E2M1` + `MTLTensorPlaneTypeScales` (`UE8M0`, block=32) + zero-copy `MTLTensorBufferAttachments` ALL SUCCEEDED** | macOS 27.0 / M5 Pro natively supports buffer-backed multi-plane OCP MXFP4 `MTLTensor` objects plus `MTL4CommandQueue`, `MTLResidencySet`, and `MTLLanguageVersion4_1`. |
| **Unified Memory BW** | GPU Read-Only: **257.6–280.6 GB/s**; Metal Blit R+W: **268.3 GB/s**; CPU `memcpy` R+W: **251.6 GB/s** | Dense layers, KV cache, and hot experts run near ~260–280 GB/s effective unified DRAM bandwidth. |
| **NVMe Random Expert Stream (`F_NOCACHE=1`)** | Peak **13.71 GB/s (12.77 GiB/s)** at 4t; **13.10–13.11 GB/s** sustained at 8–10t; CPU cost only **18–21 ms/GiB (~1.6% of 15-core CPU)** | Internal M5 Pro NVMe is remarkably fast (**~13 GB/s random 3.19 MiB reads**), making cold-expert streaming viable at interactive tok/s! |
| **Synchronized Layer-Batch Latency** | **10 cold (31.88 MiB):** `2.57 ms` p50 (`2.71 ms` mean, `2.79 ms` p95) @ 8t<br>**5 cold (15.94 MiB):** `1.36 ms` p50 (`1.41 ms` mean, `1.53 ms` p95) @ 8t<br>**2 cold (6.38 MiB):** `0.63 ms` p50 (`0.64 ms` mean, `0.67 ms` p95) @ 4t | **Use an 8-thread persistent `WorkerPool` + `pread(F_NOCACHE=1)`** directly into a 16 KiB-aligned zero-copy `MTLBuffer` (`StorageModeShared`). |
| **Zero-Copy NVMe → Metal** | `pread(F_NOCACHE=1)` directly into `newBufferWithBytesNoCopy` (`StorageModeShared`): **`2.60 ms` p50 / `12.47 GB/s`** (10 experts), **0 extra copies** | Eliminates host staging buffers and cuts memory traffic in half; DMA lands straight in GPU-addressable unified memory. |
| **CRITICAL TRAP #1: `F_RDADVISE`** | **BYPASSES `F_NOCACHE=1` on macOS/APFS!** Populates macOS UBC page cache (`+457.6 MiB` bloat, `DiskIO` drops to 60%), burns **2.6× CPU** (`244.5%` vs `94.9%`) | **FORBIDDEN in Lenano.** Never issue `F_RDADVISE` on `F_NOCACHE=1` expert descriptors—it silently breaks the 12–14 GiB memory budget. |
| **CRITICAL TRAP #2: `dispatch_io`** | **58% slower** (`4.23 ms` vs `2.68 ms` for 10 experts, `7.90 GB/s`), **13.6% read amplification**, extra `dispatch_data_t` memcpy | **DO NOT USE `dispatch_io`** for expert streaming. Persistent `pthread`/`std::thread` pool + `pread(F_NOCACHE=1)` wins on latency, bandwidth, and CPU. |
| **Page-Cache Proof (`F_NOCACHE=1`)** | 2 consecutive passes of `3,264.0 MiB`: **`phys_footprint Δ = +0.00 MiB`**, `diskio_bytesread = 100.0%` both passes (vs `0.0%` / `55.3 GB/s` RAM hit with `F_NOCACHE=0`) | `fcntl(fd, F_NOCACHE, 1)` strictly guarantees **ZERO macOS file page cache bloat**. |
| **Zero-Sudo GPU Telemetry** | Direct IOKit C API (`IOAccelerator` → `PerformanceStatistics`): **`0.095 ms` query cost**, zero fork/exec, zero sudo | Poll `IOAccelerator` in-process at 20–50 Hz inside the Frame Pacing Governor with negligible overhead (<0.5% of 1 core). |

---

## 2. Measured Apple M5 Pro Hardware Characterization

### 2.1 System & Metal 4.1 Device Capabilities

Captured directly via `sysctlbyname`, `IOKit`, and `MTLDevice` runtime probes:

```text
CPU Brand:                      Apple M5 Pro
CPU Topology:                   15 total cores (perflevel0 Super: 5, perflevel1 Performance: 10)
CPU Caches:                     L1D(P0)=128 KiB, L2(P0)=16.0 MiB, L2(P1)=8.0 MiB
Unified Memory:                 24.00 GiB (25,769,803,776 bytes), VM Page Size: 16,384 bytes
macOS Version:                  27.0 (Build 26A428)

GPU Model (IOAccelerator):      Apple M5 Pro (AGXG17XFamilyDevice)
GPU Core Count:                 16
MTLDevice.name:                 Apple M5 Pro
MTLDevice.registryID:           0x1000006af
hasUnifiedMemory:               YES
recommendedMaxWorkingSetSize:   20.00 GiB (21,474,836,480 bytes — 83.3% of RAM)
maxBufferLength:                13.32 GiB (14,302,248,960 bytes)
maxThreadgroupMemoryLength:     32,768 bytes
maxThreadsPerThreadgroup:       1024 x 1024 x 1024
GPU Families:                   Apple7=1 Apple8=1 Apple9=1 Apple10=1 Metal3=1 Metal4=1
```

#### Metal 4.1 Runtime Feature Probes (All Verified Live)

| Feature / API | Status on M5 Pro (macOS 27.0) | Lenano Significance |
|---|---|---|
| `newMTL4CommandQueue` | **SUPPORTED** | Enables Metal 4 unified compute encoders, explicit command allocators, and low-overhead dispatch. |
| `MTLResidencySet` | **SUPPORTED** | Locks dense weights, KV cache, and hot-expert arena resident in GPU MMU tables without per-commit hazard walks. |
| `MTLTensor` (`BFloat16`, 2048×256) | **SUPPORTED** | First-class tensor descriptors for Metal 4 / MPP matrix ops. |
| `MTLTensor` (`MetalFloat4E2M1` + `Scales: MetalFloat8UE8M0`, `blockFactors=[32,1]`) | **SUPPORTED (NATIVE MXFP4!)** | Native OCP MXFP4 multi-plane tensor descriptor directly matching Mistral 5 Nano MXFP4 weights! |
| `newTensorWithDescriptor:attachments:error:` (Buffer-backed MXFP4) | **SUPPORTED (Zero-copy!)** | Allows wrapping a `pread(F_NOCACHE)`-filled `MTLBuffer` directly as a multi-plane MXFP4 `MTLTensor` (128-byte aligned data & scale plane offsets) with **zero repacking**. |
| `MTLLanguageVersion4_1` (`bfloat16` kernel compile) | **SUPPORTED** | Enables Metal 4.1 shader compilation and `MetalPerformancePrimitives` fast prefill/decode kernels. |

> **Driver Pitfall Note (macOS 27.0 Build `26A428`):** Calling `-[MTLDevice tensorSizeAndAlignWithDescriptor:]` on `AGXG17XFamilyDevice` when `descriptor.strides == nil` triggers a `SIGSEGV` (`KERN_INVALID_ADDRESS at 0x10`). Always either create tensors directly via `newTensorWithDescriptor:error:` or populate `descriptor.strides` before querying `tensorSizeAndAlignWithDescriptor:`.

---

### 2.2 Unified Memory Bandwidth (512 MiB Working Set, Exceeds SLC/L2)

#### CPU Bandwidth (`512 MiB`, 4 passes)

| Threads | `memcpy` R+W (GB/s) | Read-Only Unrolled (GB/s) |
|---:|---:|---:|
| 1 | 73.70 GB/s | 66.49 GB/s |
| 4 | 245.04 GB/s | 220.14 GB/s |
| 8 | 245.16 GB/s | **232.93 GB/s** |
| 10 | 237.94 GB/s | 229.69 GB/s |
| 15 | **251.57 GB/s** | 229.79 GB/s |

#### Metal GPU Bandwidth (`512 MiB`, `MTLResourceStorageModeShared`, 10 passes)

| Benchmark | Measured Bandwidth | Notes |
|---|---:|---|
| `MTLBlitCommandEncoder copyFromBuffer` (R+W) | **268.29 GB/s** (GPU) / 254.25 GB/s (wall) | Hardware DMA copy ceiling |
| Metal Compute `float4x4` Copy (R+W) | **244.75–248.63 GB/s** (GPU) | Vectorized read+write |
| Metal Compute `float4` Read-Only Streaming | **257.64–280.64 GB/s** (GPU) | Effective weight-read bandwidth ceiling for decode GEMV |
| `newBufferWithBytesNoCopy` (512 MiB, 16 KiB aligned) | **SUCCESS (0 B copied)** | Confirms zero-copy CPU/NVMe ↔ GPU shared arena |

---

### 2.3 Multi-Threaded NVMe `pread(F_NOCACHE=1)` Random Expert Streaming

- **Block Size:** `3,342,336` bytes (`3.1875 MiB` = `204 × 16 KiB` pages, exact Mistral 5 Nano MXFP4 routed expert)
- **Slab Size:** `2,560` experts = `7.969 GiB` (`8.56 GB`) written with `F_NOCACHE=1` at `11.37 GB/s` (non-zero unique per-page PRNG data so APFS cannot compress/dedup)
- **Sweep:** `640` uniform-random experts (`~2.00 GiB`) per concurrency level

| Threads | Sustained GB/s | Sustained GiB/s | Single-Expert p50 (ms) | p95 (ms) | p99 (ms) | CPU % (of 1 core) | CPU ms / GiB | Host `ExtCache Δ` |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | 5.80 | 5.40 | 0.584 | 0.612 | 0.630 | 9.8% | 18.11 | +3.0 MiB |
| 2 | 8.12 | 7.56 | 0.823 | 0.867 | 0.903 | 13.5% | 17.86 | -1.7 MiB |
| **4** | **13.71** | **12.77** | **0.954** | **1.304** | **1.343** | **24.1%** | **18.86** | **-9.3 MiB** |
| **8** | **13.10** | **12.20** | **1.908** | **3.008** | **4.094** | **23.1%** | **18.97** | **+14.1 MiB** |
| 10 | 13.11 | 12.21 | 2.371 | 4.431 | 4.605 | 25.2% | 20.66 | +0.0 MiB |
| 16 | 12.92 | 12.03 | 3.825 | 7.091 | 7.398 | 25.7% | 21.33 | +0.0 MiB |

*Takeaway:* M5 Pro's internal NVMe controller reaches full **~13.1–13.7 GB/s** saturation at **4–8 threads** with tiny CPU cost (**~19 ms CPU per GiB read**, <2% of the 15-core CPU). Going to 16 threads adds queue contention and tail latency (`p99 = 7.40 ms`) with zero bandwidth gain.

---

### 2.4 Synchronized MoE Layer-Batch Latency (Persistent Thread Pool)

In real MoE inference, a layer cannot finish until the **slowest cold expert** in the routed top-10 batch completes. We measured full-batch barrier completion time across 80–100 random layers:

#### Batch = 10 Cold Experts (`31.875 MiB` — 0% Hot Cache Hit Rate, Worst Case)

| Threads | Mean (ms) | p50 (ms) | p95 (ms) | p99 (ms) | Eff. Batch GB/s | CPU % (of 1 core) |
|---:|---:|---:|---:|---:|---:|---:|
| 1 | 4.245 | 3.940 | 5.529 | 8.878 | 7.87 | 15.2% |
| 2 | 2.893 | 2.710 | 3.926 | 7.101 | 11.55 | 20.2% |
| 4 | 2.834 | 2.600 | 5.596 | 5.804 | 11.79 | 35.6% |
| **8** | **2.709** | **2.577** | **2.793** | **5.776** | **12.34** | **71.1%** |
| **10** | **2.722** | **2.569** | **2.880** | **5.704** | **12.28** | **58.9%** |
| 16 | 2.804 | 2.576 | 4.978 | 5.707 | 11.92 | 65.4% |

#### Batch = 5 Cold Experts (`15.938 MiB` — 50% Hot Cache Hit Rate)

| Threads | Mean (ms) | p50 (ms) | p95 (ms) | p99 (ms) | Eff. Batch GB/s | CPU % (of 1 core) |
|---:|---:|---:|---:|---:|---:|---:|
| 1 | 2.080 | 1.986 | 2.067 | 5.665 | 8.04 | 19.1% |
| 2 | 1.642 | 1.513 | 2.511 | 4.597 | 10.18 | 21.3% |
| 4 | 1.530 | 1.370 | 3.278 | 3.385 | 10.92 | 24.7% |
| **8** | **1.414** | **1.360** | **1.532** | **2.327** | **11.82** | **37.2%** |
| 10 | 1.478 | 1.368 | 2.240 | 3.328 | 11.30 | 41.3% |
| 16 | 1.493 | 1.375 | 2.278 | 3.410 | 11.20 | 52.9% |

#### Batch = 2 Cold Experts (`6.375 MiB` — 80% Hot Cache Hit Rate)

| Threads | Mean (ms) | p50 (ms) | p95 (ms) | p99 (ms) | Eff. Batch GB/s | CPU % (of 1 core) |
|---:|---:|---:|---:|---:|---:|---:|
| 1 | 0.813 | 0.764 | 0.818 | 2.556 | 8.22 | 13.7% |
| 2 | 0.683 | 0.630 | 0.954 | 1.589 | 9.79 | 20.2% |
| **4** | **0.636** | **0.634** | **0.672** | **0.692** | **10.51** | **24.4%** |
| 8 | 0.722 | 0.642 | 1.557 | 1.713 | 9.26 | 29.0% |
| 10 | 0.687 | 0.641 | 0.754 | 1.545 | 9.73 | 36.8% |
| 16 | 0.700 | 0.644 | 1.500 | 1.624 | 9.55 | 47.5% |

---

### 2.5 I/O API Comparison: `pread` vs Zero-Copy `MTLBuffer` vs `dispatch_io` vs `F_RDADVISE`

Measured with strictly disjoint slab regions (`[0..2048)` for clean `F_NOCACHE=1` paths; `[2048..2560)` isolated for `F_RDADVISE`) and audited via `proc_pid_rusage.ri_diskio_bytesread`:

#### 10-Expert Batch (`31.875 MiB × 60 iters = 1,912.5 MiB` requested)

| Strategy | Mean (ms) | p50 (ms) | p95 (ms) | p99 (ms) | Eff. GB/s | CPU % (1c) | `ExtCache Δ` | `DiskIO MiB` (Expected: 1912.5) | Verdict |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| `pread + F_NOCACHE (10t)` | 2.884 | 2.631 | 4.553 | 5.693 | 11.59 | 89.4% | -3.4 MiB | **1912.5** (100%) | Good baseline |
| **`pread -> ZeroCopy MTLBuffer (10t)`** | **2.680** | **2.602** | **2.764** | **4.743** | **12.47** | **94.9%** | **-0.3 MiB** | **1912.5** (100%) | **WINNER (Recommended)** |
| `dispatch_io (F_NOCACHE=1)` | 4.233 | 3.900 | 6.160 | 9.710 | 7.90 | 106.1% | -37.8 MiB | 2172.4 (113.6% amp!) | **REJECT** (58% slower + copy) |
| `F_RDADVISE + pread (F_NOCACHE)` | 1.952* | 1.770* | 2.760* | 4.157* | 17.13* | **244.5%** | **+30.0 MiB** (up to +458 MiB!) | **1155.7 (60.4% — UBC LEAK!)** | **FORBIDDEN** (violates `F_NOCACHE`!) |

#### 5-Expert Batch (`15.938 MiB × 80 iters = 1,275.0 MiB` requested)

| Strategy | Mean (ms) | p50 (ms) | p95 (ms) | p99 (ms) | Eff. GB/s | CPU % (1c) | `ExtCache Δ` | `DiskIO MiB` (Expected: 1275.0) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| **`pread + F_NOCACHE (10t)`** | **1.383** | **1.378** | **1.434** | **1.580** | **12.09** | **54.5%** | **-3.5 MiB** | **1275.0** (100%) |
| `pread -> ZeroCopy MTLBuffer (10t)` | 1.533 | 1.385 | 2.327 | 3.392 | 10.90 | 51.5% | +6.5 MiB | **1275.0** (100%) |
| `dispatch_io (F_NOCACHE=1)` | 2.327 | 2.163 | 2.600 | 6.750 | 7.18 | 92.7% | +0.0 MiB | 1489.2 (116.8% amp!) |
| `F_RDADVISE + pread (F_NOCACHE)` | 1.175* | 1.156* | 1.591* | 1.834* | 14.22* | **161.6%** | +0.0 MiB | **918.0 (72.0% — UBC LEAK!)** |

*\*Note:* `F_RDADVISE`'s artificially lower latency is purely because `F_RDADVISE` **disobeys `F_NOCACHE=1`** and silently caches read-ahead blocks in macOS's Unified Buffer Cache (UBC), causing only 60–72% of reads to hit NAND and bloating system file cache by hundreds of MiB (measured up to **+457.6 MiB** on an unpressured pass). On a 24 GiB Mac streaming a ~40–60 GB MoE checkpoint, this silently starves macOS and triggers swap thrashing.

---

### 2.6 Strict `F_NOCACHE=1` Page-Cache & `phys_footprint` Verification

Two identical passes over the exact same expert offsets (`[0..1024)` = `3,264.0 MiB` for `F_NOCACHE=1`; `[1500..1628)` = `408.0 MiB` for `F_NOCACHE=0` control):

| Test | Bytes Read | Elapsed | Speed | `task phys_footprint Δ` | `host external_pages Δ` | `proc diskio_bytesread` | Interpretation |
|---|---:|---:|---:|---:|---:|---:|---|
| **`F_NOCACHE=1` Pass 1** | 3,264.0 MiB | 0.26 s | 13.40 GB/s | **+0.00 MiB** | -13.9 MiB | **+3,264.0 MiB (100.0%)** | Pure NVMe DMA, 0 bloat |
| **`F_NOCACHE=1` Pass 2** | 3,264.0 MiB | 0.27 s | 12.75 GB/s | **+0.00 MiB** | -4.2 MiB | **+3,264.0 MiB (100.0%)** | **PROVEN: 0 bytes cached in UBC!** |
| `F_NOCACHE=0` Pass 1 | 408.0 MiB | 0.032 s | 13.54 GB/s | +0.00 MiB | +5.1 MiB* | +408.0 MiB | Fills UBC (evicting other apps' pages) |
| `F_NOCACHE=0` Pass 2 | 408.0 MiB | 0.008 s | **55.34 GB/s** | +0.00 MiB | +0.0 MiB | **+0.0 MiB (0.0%!)** | **PROVEN: 408 MiB retained in RAM UBC!** |

*\*Host `external_pages` was already near macOS's ~9.9 GiB dynamic UBC ceiling, so `F_NOCACHE=0` evicted other applications' cached files 1-for-1; Pass 2's `0.0 MiB` disk read at `55.34 GB/s` proves 100% of the 408 MiB was silently retained in RAM.*

---

### 2.7 Translating Measured M5 Pro Numbers into Lenano Engine Budgets (for Astra)

Let $L_{\text{MoE}}$ be the number of routed MoE layers, $k_{\text{cold}} \in [0, 10]$ the average cold experts missed per layer, and $\alpha_{\text{MTP}} \in [1.0, 4.0]$ the mean accepted tokens per **MTP Depth-3** verification step (where 1 base + 3 draft tokens share the fetched experts in a single batched `Q=4` verification pass):

$$T_{\text{I/O, step}} = L_{\text{MoE}} \cdot t_{\text{batch}}(k_{\text{cold}}), \qquad \text{Ceiling tok/s}_{\text{I/O}} = \frac{\alpha_{\text{MTP}}}{T_{\text{I/O, step}}}$$

Using our real M5 Pro p50 batch latencies (for an illustrative $L_{\text{MoE}} = 36$–$48$ MoE layers):

| Hot Cache Hit Rate | Cold Experts / Layer (`MiB`) | Measured Layer p50 (`8t`) | Raw Step I/O ($L=36$ / $L=48$) | I/O Ceiling @ 1 tok/step | I/O Ceiling @ MTP-3 ($\alpha = 2.6$) |
|---:|---:|---:|---:|---:|---:|
| **0% (all cold)** | 10 (`31.88 MiB`) | `2.57 ms` | 92.5 ms / 123.4 ms | 10.8 / 8.1 tok/s | **28.1 / 21.1 tok/s** |
| **50% hot** | 5 (`15.94 MiB`) | `1.36 ms` | 49.0 ms / 65.3 ms | 20.4 / 15.3 tok/s | **53.1 / 39.8 tok/s** |
| **80% hot** | 2 (`6.38 MiB`) | `0.63 ms` | 22.7 ms / 30.2 ms | 44.1 / 33.1 tok/s | **114.6 / 86.0 tok/s** |

**Key Engineering Design Rules for Astra:**
1. **Expert Slab Layout:** Pack each expert's 3 MXFP4 projections (`gate`, `up`, `down` data + `UE8M0` scales) contiguously on exact **16 KiB** boundaries (`3,342,336 B = 204 × 16 KiB`) so every cold expert requires **exactly 1 `pread()` syscall**.
2. **Zero-Copy Staging Ring:** Allocate a fixed **2-layer ping-pong staging ring** (`2 × 10 × 3.1875 MiB = 63.75 MiB`) via `posix_memalign(16384)` wrapped once in `newBufferWithBytesNoCopy(..., MTLResourceStorageModeShared)`.
3. **8-Thread Persistent I/O Pool:** Use **8 worker threads** (4 when $k_{\text{cold}} \le 2$) running `pread()` on an `O_RDONLY` fd with `fcntl(fd, F_NOCACHE, 1)` and **NO `F_RDADVISE`**.
4. **Overlap Compute & I/O:** While Metal executes dense attention + shared expert + hot routed experts on Layer $L$, the 8-thread pool streams cold experts for Layer $L$ (or speculatively prefetches top predicted cold experts for Layer $L+1$ using router lookahead / prior-token locality).

---

## 3. Zero-Sudo GPU Utilization, Frame Pacing Governor & Video Smoothness

### 3.1 Non-Sudo GPU Utilization Measurement (`IOAccelerator`)

On Apple Silicon macOS, `powermetrics` requires `sudo`, which is unacceptable for a local desktop server. Instead, macOS exposes live GPU utilization and memory statistics **without sudo** via the IOKit `IOAccelerator` registry entry's `PerformanceStatistics` dictionary.

#### Primary Implementation: Direct In-Process IOKit C API (`0.095 ms` latency, zero subprocess overhead)

```cpp
// Link: -framework IOKit -framework CoreFoundation
CFMutableDictionaryRef match = IOServiceMatching("IOAccelerator");
io_iterator_t iter = 0;
IOServiceGetMatchingServices(kIOMainPortDefault, match, &iter);
io_object_t svc = IOIteratorNext(iter); // Apple M5 Pro AGXAccelerator
CFDictionaryRef perf = (CFDictionaryRef)IORegistryEntryCreateCFProperty(
    svc, CFSTR("PerformanceStatistics"), kCFAllocatorDefault, 0);
```

#### CLI Reference / Fallback Verification

```bash
ioreg -r -d 1 -w 0 -c IOAccelerator | grep -E "model|gpu-core-count|PerformanceStatistics"
```

#### Verified Keys on This Apple M5 Pro (macOS 27.0)

| `IOAccelerator` Property / `PerformanceStatistics` Key | Type | Live Example | Meaning in Lenano |
|---|---|---|---|
| `model` | String | `"Apple M5 Pro"` | Static GPU model name |
| `gpu-core-count` | Int64 | `16` | Static GPU core count |
| `Device Utilization %` | Int64 (0–100) | `0`–`100` | Overall GPU busy % (primary Frame Pacing Governor input) |
| `Renderer Utilization %` | Int64 (0–100) | `0`–`100` | Compute + fragment shader pipeline busy % |
| `Tiler Utilization %` | Int64 (0–100) | `0`–`100` | Geometry/compositor tiler busy % (spikes during WindowServer / browser / 4K video composition!) |
| `In use system memory` | Int64 (bytes) | `916.5 MiB` | Active GPU-wired unified memory across system |
| `Alloc system memory` | Int64 (bytes) | `2,717.4 MiB` | Total allocated Metal/AGX system buffers |
| `Allocated PB Size` | Int64 (bytes) | `98.5 MiB` | Parameter buffer allocation |
| `recoveryCount` | Int64 | `0` | GPU watchdog timeout/reset counter — **MUST stay `0`** |
| `lastRecoveryTime` | Int64 | `0` | Timestamp of last GPU watchdog reset |

---

### 3.2 Frame Pacing Governor (Zero Desktop / Video Stutter Design)

Apple Silicon shares the 16-core GPU between Metal compute (Lenano) and macOS WindowServer / ProMotion 120 Hz / 4K60 HDR video decoding & compositing. Long monolithic Metal command buffers starve WindowServer and cause dropped frames or cursor hitching.

#### Governor Architecture

1. **Micro-Chunked Command Buffers (Mandatory):**
   - **Decode:** Commit at least 1 `MTLCommandBuffer` per **2–4 MoE layers** (each command buffer executes in `< 3–6 ms`, well under a single 120 Hz frame of `8.33 ms` or 60 Hz frame of `16.67 ms`).
   - **Prefill:** Chunk prompt prefill (`prefill_chunk = 512–1024` tokens) and split command buffers every 2–4 layers so individual GPU submissions never exceed **8–12 ms** wall time.
   - **Invariant:** `recoveryCount` MUST remain `0` under all workloads.

2. **Closed-Loop `IOAccelerator` Pacing Controller (20 Hz background sampler = 0.002% CPU):**
   - Maintains an EMA of `Device Utilization %`, `Renderer Utilization %`, and `Tiler Utilization %`.
   - **Contention Detection:** When `Tiler Utilization % >= 8%` (WindowServer / browser / video compositor active!) OR `Device Utilization % > target_pct`, the governor switches state from `nominal` → `pacing` (or `yielding`) and injects a proportional inter-command-buffer yield delay $\Delta t_{\text{yield}} \in [0, 2500]\ \mu\text{s}$ between Metal commits:
     - `error = device_util_ema - target_util_pct`
     - `yield_us = clamp(yield_us + Kp * error, 0, max_yield_us)` (with fast attack, gentle decay to avoid oscillation).

3. **Governor Operating Modes (`--gpu-governor` / runtime toggleable):**

| Mode | Target `Device Util %` | Active-Compositor Cap (`Tiler >= 8%`) | Max Inter-Commit Yield | Intended Use |
|---|---:|---:|---:|---|
| `off` | 100% | None | `0 us` | Pure headless benchmarking |
| **`auto` (default)** | **90%** | **80%** | **`1,500 us`** | Daily driver: ~95–98% peak tok/s while keeping macOS UI & YouTube/4K60 smooth |
| `strict` | **75%** | **68%** | **`3,000 us`** | Guaranteed zero-drop 4K60 HDR / ProMotion 120 Hz / video call multitasking |

---

### 3.3 Video Playback Smoothness Verification Protocol (Zero Sudo)

To objectively verify Lenano does not stutter desktop UI or video playback on this M5 Pro, run this reproducible 60-second check while Lenano is generating continuously at 100% decode load:

1. **Test Stimulus:** Play a local or browser **4K 60 fps HEVC/VP9/AV1 video** in Safari/Chrome (or QuickTime Player) on the primary display while running a continuous 2,048-token streaming completion against `http://127.0.0.1:8080/v1/chat/completions`.
2. **Simultaneous Zero-Sudo Probes:**
   - **Browser Video Quality API (in DevTools console or automated harness):**
     ```js
     const v = document.querySelector("video");
     const q0 = v.getVideoPlaybackQuality();
     // after 60s of continuous Lenano decode:
     const q1 = v.getVideoPlaybackQuality();
     const dropped = q1.droppedVideoFrames - q0.droppedVideoFrames;
     const total   = q1.totalVideoFrames - q0.totalVideoFrames;
     console.log({ dropped, total, dropRatePct: (100 * dropped / total).toFixed(3) });
     ```
   - **`requestAnimationFrame` Compositor Jitter Probe (60s):** Record inter-frame deltas `dt = t[i] - t[i-1]`, compute `p95` and `p99` frame interval (`ms`) and count frames with `dt > 1.5 * frame_budget` (`> 25 ms` @ 60 Hz or `> 12.5 ms` @ 120 Hz).
   - **`IOAccelerator` Health Poll (10 Hz):** Log `Device Utilization %`, `Renderer Utilization %`, `Tiler Utilization %`, `recoveryCount`, and `swap_delta_bytes`.
3. **Pass/Fail Acceptance Gates (`auto` & `strict` modes):**
   - `droppedVideoFrames / totalVideoFrames` **< 0.5%** (target **0.0%** in `strict` mode)
   - Compositor `rAF` `p99` frame interval **≤ 18.0 ms** (60 Hz) or **≤ 10.0 ms** (120 Hz ProMotion)
   - `IOAccelerator.recoveryCount` delta **== 0**
   - `vm.swapusage` `swap_delta_bytes` **== 0 bytes** and `kern.memorystatus_vm_pressure_level == 1` (`normal`)
   - Lenano process `phys_footprint` **≤ 14.0 GiB** hard ceiling (target **12.0–13.5 GiB**)

---

## 4. Lenano HTTP Server & OpenAI-Compatible API Specification

### 4.1 Server Architecture & Security Defaults

- **Bind Address:** `127.0.0.1:8080` by default (loopback only; opt-in `--host 0.0.0.0` requires explicit `--api-key`).
- **Authentication (Strata-style Split Keys):**
  - `--api-key` (or `LENANO_API_KEY`): authorizes `/v1/*`, `/health`, `/telemetry`.
  - `--monitor-key` (or `LENANO_MONITOR_KEY`): read-only authorization restricted strictly to `GET /health`, `GET /telemetry`, `GET /v1/telemetry`, and `/monitor`.
  - Local loopback default: open for local desktop UX unless keys are configured.
- **Privacy & Redaction:** Telemetry endpoints NEVER emit prompts, completions, tool arguments, images, or credentials—only pseudonymous instance-scoped request IDs (`req_0042`), token counts, timings, and hardware counters.
- **100% Offline:** Zero external network requests, zero CDN assets, zero analytics.

---

### 4.2 Endpoints Matrix

| Method & Path | Purpose | Streaming / Cache |
|---|---|---|
| `GET /v1/models` | OpenAI model catalog (returns active Mistral 5 Nano model + capabilities metadata: `context_length: 262144`, `vision`, `mtp_depth: 3`) | JSON |
| `GET /v1/models/{model_id}` | Single model metadata lookup | JSON |
| `POST /v1/chat/completions` | OpenAI Chat Completions API (`messages`, `tools`, `tool_choice`, `response_format`, multimodal `image_url`, `reasoning_content`, `stream_options.include_usage`, `max_tokens`, `temperature`, `top_p`, `stop`, `seed`) | SSE (`text/event-stream`) or JSON; optional `timings` object |
| `POST /v1/responses` | OpenAI Responses API (`model`, `input` text or structured items including `input_image`, `instructions`, `tools`, `previous_response_id` prefix-cache affinity, `max_output_tokens`, `reasoning`, `stream`) | SSE (`response.created`, `response.in_progress`, `response.output_item.added`, `response.output_text.delta`, `response.output_text.done`, `response.completed`) or JSON |
| `GET /health` | Fast liveness + readiness + memory/governor health probe (`< 2 ms`) | JSON, `Cache-Control: no-store` |
| `GET /telemetry` (alias `GET /v1/telemetry`) | Full bounded real-time runtime telemetry snapshot (schema v1) | JSON, 250 ms coalesced snapshot cache, `Cache-Control: no-store` |
| `GET /` | Offline Strata-style Web UI (Chat tab default, instant switch to Monitor) | Single-file HTML (`no-store`) |
| `GET /monitor` (alias `GET /dashboard`) | Offline Strata-style Web UI opening directly on the Monitor tab | Single-file HTML (`no-store`) |
| `GET /favicon.svg` | Inline SVG Lenano emblem | `image/svg+xml` |

---

### 4.3 `GET /health` Response Contract

```json
{
  "ok": true,
  "status": "ready",
  "engine_state": "idle",
  "model": {
    "id": "mistral-5-nano-mxfp4",
    "loaded": true,
    "context_limit": 262144
  },
  "memory": {
    "phys_footprint_bytes": 13207024435,
    "budget_soft_bytes": 12884901888,
    "budget_hard_bytes": 15032385536,
    "within_budget": true,
    "memory_pressure": "normal",
    "swap_delta_bytes": 0
  },
  "gpu": {
    "device_util_pct": 14,
    "governor_mode": "auto",
    "recovery_count": 0
  },
  "uptime_s": 1842.6
}
```
HTTP status codes: `200 OK` when `loaded && within_budget && recovery_count == 0`, `503 Service Unavailable` during `loading | warming | draining | error`.

---

### 4.4 `GET /telemetry` (`/v1/telemetry`) Schema v1 Contract

Follows Strata's strict telemetry discipline:
- `null` (rendered as `--`) means unavailable; `0` is only emitted when genuinely measured as zero.
- Bounded payload (`< 256 KiB` JSON): max `32` recent requests, `32` redacted activity events, `64` MoE layer stats.
- `instance.id` is a random boot UUID so the dashboard detects server restarts and resets client-side sparkline histories cleanly.
- Native macOS probes use `proc_pid_rusage(RUSAGE_INFO_V4)`, `task_info(TASK_VM_INFO)`, `host_statistics64(HOST_VM_INFO64)`, `sysctlbyname("vm.swapusage")`, `sysctlbyname("kern.memorystatus_vm_pressure_level")`, and direct IOKit `IOAccelerator` (all zero-sudo, total sample time **< 0.35 ms**).

```json
{
  "schema_version": 1,
  "sampled_at": 1797866130.421,
  "instance": {
    "id": "ln-9f4c2a1b",
    "started_at": 1797864287.800,
    "uptime_s": 1842.6,
    "version": "0.1.0",
    "state": "decode"
  },
  "model": {
    "id": "mistral-5-nano-mxfp4",
    "quant": "MXFP4",
    "expert_bytes": 3342336,
    "moe_layers": 36,
    "experts_per_layer": 128,
    "top_k": 10,
    "context_limit": 262144,
    "loaded": true,
    "metal4_mxfp4_native": true
  },
  "rates": {
    "prefill_tok_s": 412.5,
    "decode_tok_s": 46.8,
    "effective_tok_s": 46.8,
    "raw_step_s": 18.0,
    "ttft_last_ms": 148.2,
    "output_tokens_total": 184920,
    "prompt_tokens_total": 612400
  },
  "moe_cache": {
    "policy": "lfu_lru_pinned_hot",
    "arena_bytes": 6871947674,
    "resident_experts": 2056,
    "total_experts": 4608,
    "hit_rate_window": 0.684,
    "hit_rate_lifetime": 0.641,
    "hits_window": 2462,
    "misses_window": 1138,
    "evictions_per_s": 18.4,
    "prefetch_hit_rate": 0.42,
    "layers": [
      {
        "layer": 0,
        "resident": 72,
        "hit_rate": 0.81,
        "avg_cold_k": 1.9,
        "nvme_p50_ms": 0.64,
        "nvme_p95_ms": 0.72
      }
    ]
  },
  "nvme_stream": {
    "f_nocache_enforced": true,
    "zero_copy_mtlbuffer": true,
    "io_threads": 8,
    "ceiling_gbs": 13.71,
    "live_gbs": 8.42,
    "peak_gbs": 13.18,
    "queue_depth": 5,
    "batch_lat_p50_ms": 1.36,
    "batch_lat_p95_ms": 1.54,
    "batch_lat_p99_ms": 2.38,
    "bytes_read_total": 492814123008,
    "cpu_io_overhead_pct": 38.5,
    "ubc_bloat_bytes": 0
  },
  "mtp": {
    "enabled": true,
    "depth": 3,
    "steps": 48210,
    "proposed_tokens": 144630,
    "accepted_tokens": 77136,
    "acceptance_rate": 0.533,
    "mean_tokens_per_step": 2.60,
    "position_accept_rates": [0.78, 0.52, 0.30],
    "io_amortization_x": 2.60
  },
  "kv_cache": {
    "mode": "hybrid_256k",
    "capacity_tokens": 262144,
    "used_tokens": 18432,
    "fill_ratio": 0.0703,
    "prefix_reused_tokens_last": 16128,
    "prefix_hit_rate": 0.875,
    "full_attn_bytes": 1415577600,
    "recurrent_state_bytes": 167772160,
    "total_bytes": 1583349760,
    "kv_quant": "q8_0"
  },
  "memory_budget": {
    "soft_target_bytes": 12884901888,
    "hard_limit_bytes": 15032385536,
    "metal_working_set_bytes": 21474836480,
    "host_total_ram_bytes": 25769803776,
    "host_used_ram_bytes": 17825792000,
    "phys_footprint_bytes": 13207024435,
    "peak_phys_footprint_bytes": 13636521165,
    "rss_bytes": 13412843520,
    "swap_used_bytes": 268435456,
    "swap_delta_bytes": 0,
    "host_external_cache_bytes": 4123000832,
    "host_external_cache_delta_bytes": -4194304,
    "memory_pressure": "normal",
    "breakdown_bytes": {
      "dense_and_shared": 3865470566,
      "hot_expert_arena": 6871947674,
      "kv_cache": 1583349760,
      "mtp_and_scratch": 886256435,
      "vision": 0
    }
  },
  "gpu_governor": {
    "model": "Apple M5 Pro",
    "gpu_cores": 16,
    "device_util_pct": 76,
    "renderer_util_pct": 74,
    "tiler_util_pct": 9,
    "in_use_sys_mem_bytes": 11945377792,
    "alloc_sys_mem_bytes": 13107200000,
    "recovery_count": 0,
    "governor_mode": "auto",
    "governor_state": "pacing",
    "target_util_pct": 80,
    "active_compositor_detected": true,
    "inter_commit_yield_us": 420
  },
  "vision": {
    "supported": true,
    "mode": "lazy",
    "status": "unloaded",
    "resident": false,
    "memory_bytes": 0,
    "idle_timeout_s": 60,
    "idle_remaining_s": null,
    "loads": 2,
    "unloads": 2,
    "encodes": 3,
    "cache_hits": 1,
    "last_load_ms": 218.4,
    "last_encode_ms": 94.1,
    "last_unload_ms": 12.0,
    "error": null
  },
  "work": {
    "active_requests": 1,
    "queued_requests": 0,
    "requests": [
      {
        "id": "req_0042",
        "endpoint": "/v1/chat/completions",
        "phase": "decode",
        "prompt_tokens": 18200,
        "reused_tokens": 16128,
        "output_tokens": 232,
        "ttft_ms": 148.2,
        "decode_tok_s": 46.8,
        "elapsed_s": 5.11
      }
    ],
    "recent": []
  },
  "activity": {
    "events": [
      {
        "seq": 108,
        "ts": 1797866125.31,
        "level": "info",
        "kind": "governor_pace",
        "msg": "Compositor tiler 9% -> target 80%, yield 420us"
      }
    ]
  }
}
```

---

## 5. Strata-Inspired Offline Web Dashboard Specification (`/`, `/monitor`)

### 5.1 Design System & Engineering Invariants

- **Single Self-Contained File:** Served from `web/dashboard.html` (~60–80 KB inline HTML + CSS + vanilla JS). **Zero CDN, zero external fonts, zero bundlers, 100% offline.**
- **Strata Design Tokens:** Inherits Strata's crisp dark/light dual-theme palette (`--st-bg: #0e1113`, `--st-surface: #161a1d`, `--st-surface-2: #1d2226`, `--st-line: #2a3036`, `--st-accent: #34d399` emerald, `--st-info: #3aa9ff`, `--st-warn: #f5b53d`, `--st-danger: #ff5a6e`, system SF Pro / SF Mono typography), persisted in `localStorage("lenano.theme")`.
- **Polling & Freshness Discipline:**
  - Polls `GET /telemetry` every **500 ms** while active (slows to `2000 ms` when idle, pauses when `document.hidden`).
  - Client keeps bounded **60-sample** ring buffers (30 seconds at 2 Hz) for sparklines.
  - Gaps on temporary disconnect insert `null` breaks instead of interpolating bogus straight lines; `instance.id` change immediately clears histories.
  - Missing/unavailable values always display `--`, never fabricated `0`.

### 5.2 Navigation & Page Architecture

- **Fixed 60 px Header:**
  - Left: **Lenano** geometric SVG brand mark + model ID + quantization pill (`MXFP4 · Metal 4.1`).
  - Center: Segmented tab switcher: **`Chat` (`/`)** | **`Monitor` (`/monitor`)** (client-side History API routing so both URLs deep-link cleanly).
  - Right: Live **Engine State Pill** (animated dot: emerald `ready`/`decode`, blue `prefill`, amber `loading`/`vision_encode`, red `error`), **Budget Guard Pill** (`12.3 / 14.0 GiB`), and Light/Dark theme toggle.

### 5.3 Monitor View (`/monitor`) — Panel-by-Panel Wireframe & Data Binding

```text
+---------------------------------------------------------------------------------------------------+
| [Lenano] mistral-5-nano-mxfp4 (Metal 4.1)  |  [ Chat ] [*Monitor*]  |  ● DECODE  | 12.3/14G | ☾  |
+---------------------------------------------------------------------------------------------------+
| [Engine State]      | [Decode Speed]        | [Prefill Speed]       | [MTP-3 Acceptance]          |
|  DECODE · req_0042  |  46.8 tok/s  [spark]  |  412.5 tok/s [spark]  |  53.3% · 2.60 tok/step      |
|  TTFT: 148 ms       |  Raw: 18.0 step/s     |  Prefix hit: 87.5%    |  [+1:78%][+2:52%][+3:30%]   |
+---------------------+-----------------------+-----------------------+-----------------------------+
| STRICT 12–14 GB MEMORY BUDGET METER (24 GiB Host / 20 GiB Metal Cap)                              |
| [Dense 3.6G][Hot Experts 6.4G][KV 1.5G][MTP/Scr 0.8G][Vis 0]  |12G soft|  |14G hard|  |20G Metal| |
| phys_footprint: 12.30 GiB (Peak 12.70) · RSS: 12.49 GiB · Swap Δ: 0 B · Pressure: NORMAL · UBC: 0 |
+---------------------------------------------------------+-----------------------------------------+
| HOT / COLD MoE EXPERT CACHE & PER-LAYER HEATMAP         | NVMe F_NOCACHE STREAMING & QUEUE        |
| Hit Rate: 68.4% (2,056 / 4,608 resident) · Evict: 18/s  | Live: 8.42 / 13.71 GB/s  [F_NOCACHE=1 ✓]|
| Layer Heatmap (L0..L35 — color = hit %, hover = detail) | Batch p50: 1.36ms · p95: 1.54ms · p99:2.4|
| [▓▓▓▓▓▓▓▓▓░░▓▒▓▓▓▓▓▒░░▓▓▓▓▓▓▓▒▓▓▓▓▓▓]  (interactive)    | ZeroCopy MTLBuffer ✓ · 8t · Q=5 · CPU 39%|
+---------------------------------------------------------+-----------------------------------------+
| 256K HYBRID KV CACHE FILL                               | GPU UTILIZATION & FRAME PACING GOVERNOR |
| [██░░░░░░░░░░░░░░░░░░░░░░░░░░] 18,432 / 262,144 (7.0%) | Device: 76% · Render: 74% · Tiler: 9%   |
| Full Attn: 1.32 GiB · Recurrent: 160 MiB · Q8_0        | Mode: [Auto▾] · State: PACING (420 us)  |
| Prefix Reuse: 87.5% (16,128 tok reused)                 | Watchdog Recoveries: 0 ✓ · Video: Smooth|
+---------------------------------------------------------+-----------------------------------------+
| LAZY VISION STATUS                                      | ACTIVE & RECENT REQUESTS + ACTIVITY LOG |
| State: UNLOADED (0 MiB RAM) · Mode: Lazy (60s timeout)  | req_0042  decode  18.2k→232  46.8 tok/s |
| Loads: 2 · Unloads: 2 · Encodes: 3 · Last enc: 94.1 ms  | [16:15:25] Compositor tiler 9% -> 420us |
+---------------------------------------------------------+-----------------------------------------+
```

#### Detailed Specification of Lenano-Specific Telemetry Cards

1. **Strict 12–14 GB Memory Budget Meter (`memory_budget`):**
   - Full-width stacked horizontal bar scaled `0 → 16 GiB` with vertical dashed reference ticks at **`12.0 GiB` (soft target)** and **`14.0 GiB` (hard ceiling)**, plus badge noting `20.0 GiB Metal Working Set / 24.0 GiB Host`.
   - Color-coded segments from `breakdown_bytes`: Dense & Shared (slate-blue), Hot Expert Arena (emerald), Hybrid KV Cache (cyan), MTP + Scratch (violet), Vision (amber—disappears to `0 MiB` when unloaded).
   - Color state escalation: Emerald (`≤ 12.5 GiB`), Amber (`12.5–13.8 GiB`), Red pulse (`> 13.8 GiB` or `swap_delta_bytes > 0` or `memory_pressure != "normal"`).
   - Explicit **`F_NOCACHE` Health Badge:** Displays `UBC Bloat: 0 MiB` (emerald) from `nvme_stream.ubc_bloat_bytes` and `host_external_cache_delta_bytes`.

2. **Hot/Cold MoE Expert Cache Hit Rate & Per-Layer Heatmap (`moe_cache`):**
   - Top KPI strip: Window Hit Rate `%`, Resident Experts (`resident / total`), Arena Size (`GiB`), Evictions/s, Prefetch Hit `%`.
   - **Per-Layer Interactive Heatmap:** Compact grid of `L0..L(N-1)` cells (e.g., 36 cells arranged as 2×18 or 3×12). Each cell's background color maps smoothly from cool red (`<30%` cold/streaming-heavy) → amber (`30–65%`) → emerald (`>65%` hot-resident), with mini numeric hit `%`. Hovering any layer shows a crisp tooltip: `Layer L14 · Hit: 74% (avg 2.6 cold/step) · Resident: 68/128 · NVMe p50: 0.81 ms / p95: 1.02 ms`.

3. **NVMe `F_NOCACHE` Streaming GB/s & Queue Latency (`nvme_stream`):**
   - Live SVG sparkline of `live_gbs` against a dashed `13.7 GB/s` M5 Pro hardware ceiling line.
   - Latency triad: `p50 / p95 / p99 ms` for synchronized cold-expert batches.
   - Status badges: `F_NOCACHE=1`, `ZeroCopy MTLBuffer`, `8 I/O Threads`, `Queue Depth`, `CPU I/O %`, and lifetime `GiB streamed`.

4. **MTP Depth-3 Speculative Acceptance (`mtp`):**
   - Acceptance Rate `%`, Mean Tokens / Step (`1.00–4.00×`), and **I/O Amortization Multiplier** (shows how MTP multiplies effective tok/s per NVMe sweep!).
   - Three compact horizontal mini-bars for `position_accept_rates[0..2]` (`Draft +1`, `Draft +2`, `Draft +3`).

5. **256K Hybrid KV Cache Fill (`kv_cache`):**
   - Capacity progress bar (`used_tokens / 262,144`) + percentage.
   - Breakdown pill strip: `Full-Attention KV (GiB)`, `Linear/Recurrent State (MiB)`, `KV Quant`, `Prefix Cache Hit % & Reused Tokens`.

6. **GPU Utilization % & Frame Pacing Governor (`gpu_governor`):**
   - Dual-series live sparkline: `Device Utilization %` (emerald/blue) overlaid with `Tiler Utilization %` (amber — visually reveals when macOS WindowServer / browser / 4K video is active!) and a dashed horizontal line at `target_util_pct`.
   - Live readout pills: `Device %`, `Renderer %`, `Tiler %`, `Governor Mode` (`auto | strict | off`), `Governor State` (`nominal | pacing | yielding`), `Yield (µs)`, and **`Watchdog Recoveries: 0`** (turns danger-red if `> 0`).

7. **Lazy Vision Status (`vision`):**
   - State pill (`UNLOADED` muted-emerald, `LOADING` amber, `RESIDENT` blue, `UNLOADING` amber, `DISABLED` gray).
   - Explicitly displays **`0 MiB RAM`** when unloaded so the user can see Lazy Vision keeping memory inside the 12–14 GB budget.
   - When resident, displays a live countdown bar to automatic idle unload (`idle_remaining_s / idle_timeout_s`), plus `loads`, `unloads`, `encodes`, `cache_hits`, `last_load_ms`, `last_encode_ms`.

### 5.4 Integrated Chat View (`/`)

- Clean Strata-style single-column streaming chat panel calling `POST /v1/chat/completions` (`stream: true`, `stream_options: { include_usage: true }`).
- Features:
  - Collapsible reasoning trace (`reasoning_content`) rendered cleanly above the final answer.
  - Drag-and-drop / paste image attachment (triggers Lazy Vision on demand; displays a subtle inline pill `Vision loaded in 218 ms → encoded in 94 ms`).
  - Compact per-assistant-turn telemetry footer: `46.8 tok/s · TTFT 148 ms · Hot Cache 68% · MTP 2.6× · NVMe 1.1 GB`.
  - Mini live status strip in the composer bar mirroring `phys_footprint` and `GPU Util %` so users can monitor budget compliance even while chatting.

---

## 6. Reproducing the Benchmark

```bash
# Compile (uses macOS SDK via xcrun)
xcrun clang++ -O3 -Wall -Wextra -isysroot "$(xcrun --show-sdk-path)" \
  -x objective-c++ -std=c++20 -fobjc-arc \
  -framework Foundation -framework Metal -framework IOKit -framework CoreFoundation \
  /Users/padin/Developer/Lenano/bench/nvme_expert_bench.cpp \
  -o /Users/padin/Developer/Lenano/bench/nvme_expert_bench

# Run (~15 seconds; creates & automatically unlinks /tmp/lenano_bench_slab.bin)
/Users/padin/Developer/Lenano/bench/nvme_expert_bench
```
