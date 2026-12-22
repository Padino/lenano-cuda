# AGENTS.md — Lenano CUDA Guide for AI Agents

This repository (`lenano-cuda`) is a hardware-tuned **NVIDIA CUDA + 3-tier memory (VRAM + Pinned Host RAM + Direct I/O NVMe)** inference engine, offline Strata dashboard, and native Windows System Tray app for **Mistral 5 Nano (`NemoChonk-Nano-95B-A7B`, 95.2B total / 6.7B active)** — forked from [Padino/Lenano](https://github.com/Padino/Lenano).

Target hardware profiles:
- **Primary target:** AMD Ryzen 5 7600X + 32 GB DDR5-5600 + **RTX 4070 (12 GB VRAM, SM 89)** + WD_BLACK SN850X NVMe (Windows 11 / Linux)
- **Validated test rig (`DESKTOP-DJ572C4`):** AMD Ryzen 7 3700X + 32 GB DDR4 + **RTX 4070 Ti SUPER (16 GB VRAM, SM 89)** + SSD (tested at both full 16 GB and capped `--vram-budget-gb 12`)

---

## 1. Repository Layout

| Path | Role |
|---|---|
| `install.ps1` / `install.sh` | One-command zero-prerequisite setup (supports `irm .../install.ps1 \| iex`; auto-downloads portable Git, CMake, Ninja, MSVC 14.42 + Windows 11 SDK, CUDA 12.8.1 without UAC, builds binaries, fetches model, installs tray shortcuts) |
| `scripts/bootstrap-toolchain.ps1` | Standalone zero-UAC portable Windows toolchain bootstrapper (MinGit, CMake, Ninja, official Microsoft MSVC 14.42 + Win11 SDK, official NVIDIA CUDA 12.8.1) |
| `scripts/configure-vibe.ps1` | Auto-detects Mistral Vibe Desktop/CLI and connects `Mistral 5 Nano` (`lenano-cuda` → `http://127.0.0.1:8080/v1`) in `%USERPROFILE%\.vibe\config.toml` (with backup) |
| `CMakeLists.txt` | Builds `lenano-cuda-server` (Windows + Linux) and native Win32 `lenano-tray.exe` (Windows, zero .NET dependencies) |
| `apps/lenano-cuda-server.cpp` | Auto-probing CUDA launcher: detects VRAM & free RAM, computes optimal `--moe-cache-mib` + WDDM-safe `--pin-ram-mib` + `--moe-cache-cpu-share`, handles live `/v1/context` self-restart |
| `src/cuda/gpu_governor_cuda.cpp` | Dynamic `nvml.dll` / `libnvidia-ml.so.1` telemetry (GPU %, VRAM, Temp °C, Power W, **NVDEC video decoder %**, Win32 RAM/Pagefile Δ) + 20 Hz pacing governor (`auto`/`strict`/`off`) |
| `src/runtime/moe_telemetry.cpp` | Aggregates live MoE VRAM cache hit rates, per-layer stats, PCIe DMA / Direct I/O throughput, and latency percentiles |
| `src/runtime/telemetry.cpp` | Generates `/health` and `/telemetry` JSON (schema v2, compatible with dashboard + tray) |
| `src/runtime/http.cpp` | Routes `/`, `/monitor`, `/health`, `/telemetry`, `/v1/governor`, `/v1/context`, `/v1/models` |
| `patches/llama/0001-lenano-cuda-engine.patch` | Surgical patch on pinned `llama.cpp` `20dfac56581d693f902426bcc1bdf1e38a7283ac` (preserves zero-sync CUDA `in_graph` MoE cache!) |
| `windows-tray/lenano_tray.cpp` | Native Win32 + GDI+ + WinHTTP Obsidian & Crimson Red flyout tray app matching Lenano macOS `MenuView.swift` |
| `web/dashboard.html` | 100% offline zero-CDN Strata-style monitor + Chat UI |
| `scripts/` | `build-windows.ps1`, `start.ps1`, `download-model.ps1`, `install-tray-shortcut.ps1` |

---

## 2. Critical Engineering Constraints (Read Before Modifying!)

1. **DO NOT disable `in_graph` in `llama-moe-cache.cpp`!**
   Unlike Apple Metal Lenano (which had to disable `in_graph` for zero-copy `F_NOCACHE` into `MTLBuffer`), CUDA `llama-moe-cache.cpp` runs expert lookup, CRF eviction, and pinned H2D DMA **entirely inside the CUDA graph** with zero per-layer CPU↔GPU sync when `cb_eval == nullptr`. Never attach a per-layer `cb_eval` callback on CUDA.
2. **Always pass `--no-repack`:**
   On 32 GB RAM machines, CPU weight repacking duplicates large expert tensors in RAM and triggers severe Windows pagefile thrashing. `lenano-cuda-server.cpp` enforces `--no-repack` automatically.
3. **Windows WDDM Pinned Memory Cap:**
   Windows WDDM restricts `cudaHostRegister` pinned memory to ~50% of physical RAM (`~15–16 GiB` on a 32 GB PC). Exceeding it fails pinning or destabilizes WDDM. Keep `pin_ram_bytes <= 0.46 * total_ram` on Windows (`<= 0.68 * total_ram` on Linux).
4. **Zero-Prerequisite Portable Toolchain (`scripts/bootstrap-toolchain.ps1`):**
   Visual Studio is **not required**. On a bare Windows machine (or when VS 2026 MSVC `14.51` is installed, which crashes CUDA 12.8's `nvcc` frontend), `scripts/bootstrap-toolchain.ps1` automatically downloads official portable **MinGit**, **CMake**, **Ninja**, **MSVC 14.42 + Windows 11 SDK** (from `https://aka.ms/vs/17/release/channel`, unpacked via `msiexec /a` with zero UAC), and **NVIDIA CUDA Toolkit 12.8.1** (SHA-256 verified) into `toolchain/`. Always pass `-allow-unsupported-compiler` to `nvcc` on Windows.
5. **Recommended Model Quants (Avoid `< 3.2 bpw` GGUF!):**
   - **Best quality/speed (`3.41 bpw`, `40.60 GB`, `KLD 0.096`, `Top-1 87.75%`):** `Xylolabs/NemoChonk-Nano-95B-A7B-Preview-Uncensored-GGUF` → `IQ3_XXS`
   - **Slightly smaller (`3.32 bpw`, `39.51 GB`, `KLD 0.133`):** `mudler/NemoChonk-Nano-95B-A7B-Uncensored-APEX-GGUF` → `APEX-I-Mini`
   - **Do NOT use `IQ2_*` GGUFs:** quality collapses (`KLD 0.35–1.31`).

---

## 3. Agent Quick Commands

### Full unattended setup (Windows)
```powershell
.\install.ps1 -Variant iq3_xxs -LaunchTray
```

### Rebuild after editing C++ / Tray / Patch
```powershell
.\scripts\build-windows.ps1
```

### Run & verify server (full GPU VRAM vs 12 GB RTX 4070 simulation)
```powershell
# Auto-detect GPU VRAM (e.g. 16 GB on RTX 4070 Ti Super, 12 GB on RTX 4070)
.\scripts\start.ps1 -Context 65536 -Governor auto

# Strictly simulate RTX 4070 12 GB VRAM budget on a 16 GB card
.\scripts\start.ps1 -Context 65536 -VramBudgetGb 12 -Governor auto
```

### Verify HTTP endpoints & live inference
```powershell
curl.exe -s http://127.0.0.1:8080/health
curl.exe -s http://127.0.0.1:8080/telemetry
curl.exe -s -X POST http://127.0.0.1:8080/v1/governor -H "Content-Type: application/json" -d "{\"mode\":\"off\"}"
curl.exe -s -X POST http://127.0.0.1:8080/v1/chat/completions -H "Content-Type: application/json" -d "{\"model\":\"mistral-5-nano-iq3_xxs\",\"messages\":[{\"role\":\"user\",\"content\":\"What is 37*43? Reply with the number only.\"}],\"max_tokens\":64,\"temperature\":0}"
```

---

## 4. API & Telemetry Contract

- `GET /health` → `200 OK` (`{"ok":true,"status":"ready","engine":"lenano-cuda","model":{...},"memory":{...},"gpu":{...}}`)
- `GET /telemetry` → `200 OK` (schema v2: `instance`, `model`, `rates`, `prefill`, `moe_cache`, `nvme_stream`, `mtp`, `kv_cache`, `memory_budget`, `gpu_governor`, `vision`, `work`, `activity`)
- `GET /` and `GET /monitor` → offline HTML dashboard (`web/dashboard.html`)
- `POST /v1/governor` → `{"mode":"auto"|"strict"|"off"}`
- `POST /v1/context` → `{"context_limit":65536|131072|262144}` (triggers clean self-restart with new context)
- `GET /v1/models`, `POST /v1/chat/completions`, `POST /v1/responses` → OpenAI-compatible inference endpoints
