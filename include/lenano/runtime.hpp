#pragma once
#include "lenano/bridge.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <string>
#include <nlohmann/json.hpp>

namespace lenano {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

inline void require(bool ok, const std::string & msg) {
    if (!ok) throw std::runtime_error(msg);
}
inline double elapsed(Clock::time_point t) {
    return std::chrono::duration<double>(Clock::now() - t).count();
}
inline Json ratio(double a, double b) {
    return b > 0 ? Json(a / b) : Json(nullptr);
}

struct Config {
    std::string model = "mistral-5-nano-iq3_xxs";
    std::string quant = "IQ3_XXS";
    std::string dashboard;
    std::string monitor_key;
    std::string load_mode = "auto";
    size_t vram_budget = 0;      // 0 = auto-detect from GPU
    size_t ram_budget = 0;       // 0 = auto-detect from OS
    size_t pin_ram_bytes = 0;    // 0 = auto-safe WDDM/Linux limit
    size_t context = 65536;      // 64K default for 12-16 GB VRAM
    int moe_cache_mib = -1;      // -1 = auto
    double cpu_share = 0.20;     // hybrid CPU miss share
    int threads = 0;             // 0 = auto physical cores
    int depth = 0;               // MTP depth (0 = off unless built-in MTP present)
    bool vision = false;
    bool kv_fp8 = false;         // q8_0 default on Ada CUDA (FA native), f8_e4m3 optional
};

struct GpuCaps {
    std::string name = "NVIDIA CUDA GPU";
    uint64_t vram_total_bytes = 0;
    uint64_t vram_free_bytes = 0;
    uint64_t host_ram_total_bytes = 0;
    uint64_t host_ram_avail_bytes = 0;
    int cuda_sm_major = 8;
    int cuda_sm_minor = 9;
    bool nvml_available = false;
};

extern Config config;
extern std::atomic<int> depth;
extern std::atomic<bool> pressure;
extern std::atomic<bool> decoding;

GpuCaps probe_hardware();
void start_moe_telemetry();
void stop_moe_telemetry();
void moe_snapshot(Json & j);
void start_governor(const std::string & mode);
void stop_governor();
bool governor(const std::string & mode);
bool request_context(size_t tokens);
void sample(Json & j);
void telemetry(Json & j, bool ready, bool health);
}
