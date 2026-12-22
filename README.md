# Lenano CUDA

**Hardware-specific CUDA + 3-Tier Memory (VRAM + Pinned DDR RAM + Direct I/O NVMe) inference engine for Mistral 5 Nano (`NemoChonk-Nano-95B-A7B`, `IQ3_XXS` ~3.41 bpw / `APEX-I-Mini` ~3.32 bpw / `MXFP4_MOE` ~4.49 bpw).**

Forked from [Lenano](https://github.com/Padino/Lenano) and engineered specifically for consumer NVIDIA Ada Lovelace GPUs (**RTX 4070 12 GB** target & **RTX 4070 Ti SUPER 16 GB** test rig) paired with **32 GB DDR4/DDR5 RAM** and fast NVMe SSDs on **Windows 11** and **Linux**.

---

## Architecture Highlights

- **3-Tier Hierarchical MoE Engine (`VRAM L1` → `Pinned Host RAM L2` → `Direct I/O NVMe L3`):**
  - Preserves `llama.cpp`'s zero-sync **in-graph CUDA MoE VRAM cache** (`--moe-cache-mib`) so hot experts across all 28 MoE layers execute at full GDDR6X bandwidth (504–672 GB/s) without CPU↔GPU round-trips.
  - Unlocks WDDM-safe **CUDA pinned host RAM (`cudaHostRegister`)** for ~24 GB/s PCIe 4.0 x16 DMA transfers and falls back automatically to **Windows Overlapped `FILE_FLAG_NO_BUFFERING` / Linux `O_DIRECT`** 8-thread streaming when unpinned experts exceed free RAM.
  - Supports `--vram-budget-gb` (auto-detected by default; pass `--vram-budget-gb 12` to strictly enforce/test the RTX 4070 12 GB profile even on a 16 GB card).
- **Dynamic Prefill & Scratch Guards:** Bounded `sched_reserve` + adaptive prefill ubatch window (`2048` → `1024` → `512` → `256`) so 64K–256K hybrid contexts stay cleanly within 12–16 GB VRAM.
- **Native NVML GPU Governor (`src/cuda/gpu_governor_cuda.cpp`):** Zero-SDK dynamic `nvml.dll` / `libnvidia-ml.so.1` loader sampling GPU Core %, Memory %, **NVDEC video decoder %**, VRAM, Temp °C, Power W, and Win32 RAM/Pagefile Δ at 20 Hz. Automatically paces GPU work (`auto` / `strict` / `off`) when hardware video playback is detected.
- **Offline Strata-Style Control Plane (`web/dashboard.html`):** Zero-CDN live dashboard at `http://127.0.0.1:8080/monitor` and Chat UI at `http://127.0.0.1:8080/`.
- **Native Windows System Tray App (`windows-tray/lenano_tray.cpp`):** Zero-dependency Win32 + GDI+ + WinHTTP dark Obsidian & Crimson Red flyout matching the Lenano macOS menu bar app (Start/Stop/Restart, `64K`/`128K`/`256K` context switcher, live Prefill/Decode tok/s, GPU Governor `Auto`/`Strict`/`Off`, VRAM/RAM/Cache meters, Dashboard/Tailscale/API/Logs).

---

## Quick Start (Windows — Single `.exe` Wizard or One-Liner, Zero Prerequisites!)

Works on a completely fresh Windows 10/11 PC with **only an NVIDIA display driver installed** (no Visual Studio, no CUDA Toolkit, no Git, no CMake, no Ninja, no .NET, and **no UAC admin prompts** required):

### Option 1 — Single-File GUI Setup Wizard (Recommended)
Download and run **[`LenanoCUDA-Setup.exe`](https://github.com/Padino/lenano-cuda/releases/latest/download/LenanoCUDA-Setup.exe)** — a standalone native Windows wizard with hardware detection, progress bar, live build/download log, model selector, shortcut creation, and automatic Mistral Vibe connection.

### Option 2 — PowerShell One-Liner
```powershell
irm https://raw.githubusercontent.com/Padino/lenano-cuda/main/install.ps1 | iex
```

Or if you already cloned the repository:

```powershell
# Full automatic setup (downloads any missing build tools + builds + fetches model + tray shortcuts)
.\install.ps1 -Variant iq3_xxs -LaunchTray

# Start manually from CLI:
.\scripts\start.ps1
# Monitor UI: http://127.0.0.1:8080/monitor
# Chat UI:    http://127.0.0.1:8080/
# OpenAI API: http://127.0.0.1:8080/v1
```
