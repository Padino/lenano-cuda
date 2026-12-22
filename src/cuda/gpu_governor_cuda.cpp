#include "lenano/runtime.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <dlfcn.h>
#include <fstream>
#include <unistd.h>
#endif

namespace lenano {
std::atomic<bool> pressure{};

namespace {
// Minimal NVML ABI (dynamically loaded from nvml.dll / libnvidia-ml.so.1 — zero build-time NVML SDK required)
typedef void * nvmlDevice_t;
typedef int nvmlReturn_t;
constexpr nvmlReturn_t NVML_SUCCESS = 0;

struct nvmlMemory_t {
    unsigned long long total;
    unsigned long long free;
    unsigned long long used;
};
struct nvmlUtilization_t {
    unsigned int gpu;
    unsigned int memory;
};

struct NvmlApi {
    void * handle = nullptr;
    nvmlReturn_t (*init_v2)() = nullptr;
    nvmlReturn_t (*shutdown)() = nullptr;
    nvmlReturn_t (*device_get_handle_by_index)(unsigned int, nvmlDevice_t *) = nullptr;
    nvmlReturn_t (*device_get_name)(nvmlDevice_t, char *, unsigned int) = nullptr;
    nvmlReturn_t (*device_get_memory_info)(nvmlDevice_t, nvmlMemory_t *) = nullptr;
    nvmlReturn_t (*device_get_utilization_rates)(nvmlDevice_t, nvmlUtilization_t *) = nullptr;
    nvmlReturn_t (*device_get_decoder_utilization)(nvmlDevice_t, unsigned int *, unsigned int *) = nullptr;
    nvmlReturn_t (*device_get_encoder_utilization)(nvmlDevice_t, unsigned int *, unsigned int *) = nullptr;
    nvmlReturn_t (*device_get_temperature)(nvmlDevice_t, int, unsigned int *) = nullptr;
    nvmlReturn_t (*device_get_power_usage)(nvmlDevice_t, unsigned int *) = nullptr;
    nvmlReturn_t (*device_get_power_limit)(nvmlDevice_t, unsigned int *) = nullptr;
    nvmlReturn_t (*device_get_pcie_throughput)(nvmlDevice_t, int, unsigned int *) = nullptr;
    nvmlReturn_t (*device_get_cuda_compute_cap)(nvmlDevice_t, int *, int *) = nullptr;
    nvmlDevice_t dev = nullptr;
    bool ready = false;

    template <typename Fn>
    void load_sym(Fn & fn, const char * name) {
#ifdef _WIN32
        fn = reinterpret_cast<Fn>(GetProcAddress(static_cast<HMODULE>(handle), name));
#else
        fn = reinterpret_cast<Fn>(dlsym(handle, name));
#endif
    }

    bool init(unsigned int gpu_index = 0) {
        if (ready) return true;
#ifdef _WIN32
        handle = LoadLibraryA("nvml.dll");
        if (!handle) {
            char sysdir[MAX_PATH]{};
            if (GetSystemDirectoryA(sysdir, MAX_PATH)) {
                std::string p = std::string(sysdir) + "\\nvml.dll";
                handle = LoadLibraryA(p.c_str());
            }
        }
        if (!handle) {
            handle = LoadLibraryA("C:\\Program Files\\NVIDIA Corporation\\NVSMI\\nvml.dll");
        }
#else
        handle = dlopen("libnvidia-ml.so.1", RTLD_LAZY);
        if (!handle) handle = dlopen("libnvidia-ml.so", RTLD_LAZY);
#endif
        if (!handle) return false;
        load_sym(init_v2, "nvmlInit_v2");
        if (!init_v2) load_sym(init_v2, "nvmlInit");
        load_sym(shutdown, "nvmlShutdown");
        load_sym(device_get_handle_by_index, "nvmlDeviceGetHandleByIndex_v2");
        if (!device_get_handle_by_index) load_sym(device_get_handle_by_index, "nvmlDeviceGetHandleByIndex");
        load_sym(device_get_name, "nvmlDeviceGetName");
        load_sym(device_get_memory_info, "nvmlDeviceGetMemoryInfo");
        load_sym(device_get_utilization_rates, "nvmlDeviceGetUtilizationRates");
        load_sym(device_get_decoder_utilization, "nvmlDeviceGetDecoderUtilization");
        load_sym(device_get_encoder_utilization, "nvmlDeviceGetEncoderUtilization");
        load_sym(device_get_temperature, "nvmlDeviceGetTemperature");
        load_sym(device_get_power_usage, "nvmlDeviceGetPowerUsage");
        load_sym(device_get_power_limit, "nvmlDeviceGetEnforcedPowerLimit");
        load_sym(device_get_pcie_throughput, "nvmlDeviceGetPcieThroughput");
        load_sym(device_get_cuda_compute_cap, "nvmlDeviceGetCudaComputeCapability");

        if (!init_v2 || !device_get_handle_by_index) return false;
        if (init_v2() != NVML_SUCCESS) return false;
        if (device_get_handle_by_index(gpu_index, &dev) != NVML_SUCCESS) return false;
        ready = true;
        return true;
    }

    void close() {
        if (ready && shutdown) shutdown();
        ready = false;
        dev = nullptr;
        if (handle) {
#ifdef _WIN32
            FreeLibrary(static_cast<HMODULE>(handle));
#else
            dlclose(handle);
#endif
            handle = nullptr;
        }
    }
};

struct HostMemSample {
    uint64_t ram_total = 0;
    uint64_t ram_avail = 0;
    uint64_t ram_used = 0;
    uint64_t swap_total = 0;
    uint64_t swap_used = 0;
    uint64_t proc_rss = 0;
    uint64_t proc_private = 0;
    uint64_t disk_read_bytes = 0;
};

HostMemSample read_host_mem() {
    HostMemSample s{};
#ifdef _WIN32
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        s.ram_total = ms.ullTotalPhys;
        s.ram_avail = ms.ullAvailPhys;
        s.ram_used = ms.ullTotalPhys > ms.ullAvailPhys ? (ms.ullTotalPhys - ms.ullAvailPhys) : 0;
        const uint64_t commit_total = ms.ullTotalPageFile;
        const uint64_t commit_used = commit_total > ms.ullAvailPageFile ? (commit_total - ms.ullAvailPageFile) : 0;
        s.swap_total = commit_total > ms.ullTotalPhys ? (commit_total - ms.ullTotalPhys) : 0;
        s.swap_used = commit_used > s.ram_used ? (commit_used - s.ram_used) : 0;
    }
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pmc), sizeof(pmc))) {
        s.proc_rss = pmc.WorkingSetSize;
        s.proc_private = pmc.PrivateUsage;
    }
    IO_COUNTERS io{};
    if (GetProcessIoCounters(GetCurrentProcess(), &io)) {
        s.disk_read_bytes = io.ReadTransferCount;
    }
#else
    std::ifstream f("/proc/meminfo");
    std::string k;
    uint64_t v = 0;
    std::string unit;
    uint64_t swap_free = 0;
    while (f >> k >> v >> unit) {
        if (k == "MemTotal:") s.ram_total = v * 1024ull;
        else if (k == "MemAvailable:") s.ram_avail = v * 1024ull;
        else if (k == "SwapTotal:") s.swap_total = v * 1024ull;
        else if (k == "SwapFree:") swap_free = v * 1024ull;
    }
    s.ram_used = s.ram_total > s.ram_avail ? (s.ram_total - s.ram_avail) : 0;
    s.swap_used = s.swap_total > swap_free ? (s.swap_total - swap_free) : 0;
    std::ifstream statm("/proc/self/statm");
    uint64_t size_p = 0, res_p = 0;
    if (statm >> size_p >> res_p) {
        const uint64_t ps = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
        s.proc_rss = res_p * ps;
        s.proc_private = res_p * ps;
    }
#endif
    return s;
}

std::mutex guard;
NvmlApi nvml;
std::thread sampler;
std::atomic<bool> stop_flag{false};
std::atomic<int> delay_us{0};
std::atomic<int> mode{1}; // 0=off, 1=auto, 2=strict
Json gpu_json, mem_json;
uint64_t peak_vram = 0;
uint64_t peak_footprint = 0;
int64_t swap0 = -1;
std::string gpu_name_cached = "NVIDIA CUDA GPU";
int sm_major_cached = 8, sm_minor_cached = 9;
const char * modes[] = {"off", "auto", "strict"};

void poll_once() {
    const HostMemSample hm = read_host_mem();
    if (swap0 < 0) swap0 = static_cast<int64_t>(hm.swap_used);

    uint64_t vram_total = config.vram_budget ? config.vram_budget : (12ull << 30);
    uint64_t vram_used = 0;
    uint64_t vram_free = vram_total;
    double gpu_util = 0.0;
    double mem_util = 0.0;
    double nvdec_util = 0.0;
    double nvenc_util = 0.0;
    double temp_c = 0.0;
    double power_w = 0.0;
    double power_limit_w = 0.0;
    double pcie_rx_gbs = 0.0;
    double pcie_tx_gbs = 0.0;
    bool has_nvml = false;

    if (nvml.ready && nvml.dev) {
        has_nvml = true;
        nvmlMemory_t m{};
        if (nvml.device_get_memory_info && nvml.device_get_memory_info(nvml.dev, &m) == NVML_SUCCESS) {
            vram_total = m.total;
            vram_used = m.used;
            vram_free = m.free;
        }
        nvmlUtilization_t u{};
        if (nvml.device_get_utilization_rates && nvml.device_get_utilization_rates(nvml.dev, &u) == NVML_SUCCESS) {
            gpu_util = static_cast<double>(u.gpu);
            mem_util = static_cast<double>(u.memory);
        }
        unsigned int dec = 0, period = 0;
        if (nvml.device_get_decoder_utilization && nvml.device_get_decoder_utilization(nvml.dev, &dec, &period) == NVML_SUCCESS) {
            nvdec_util = static_cast<double>(dec);
        }
        unsigned int enc = 0;
        if (nvml.device_get_encoder_utilization && nvml.device_get_encoder_utilization(nvml.dev, &enc, &period) == NVML_SUCCESS) {
            nvenc_util = static_cast<double>(enc);
        }
        unsigned int t = 0;
        if (nvml.device_get_temperature && nvml.device_get_temperature(nvml.dev, 0 /*GPU*/, &t) == NVML_SUCCESS) {
            temp_c = static_cast<double>(t);
        }
        unsigned int pw = 0;
        if (nvml.device_get_power_usage && nvml.device_get_power_usage(nvml.dev, &pw) == NVML_SUCCESS) {
            power_w = pw / 1000.0;
        }
        unsigned int pl = 0;
        if (nvml.device_get_power_limit && nvml.device_get_power_limit(nvml.dev, &pl) == NVML_SUCCESS) {
            power_limit_w = pl / 1000.0;
        }
        unsigned int rx_kb = 0, tx_kb = 0;
        if (nvml.device_get_pcie_throughput) {
            if (nvml.device_get_pcie_throughput(nvml.dev, 1 /*RX*/, &rx_kb) == NVML_SUCCESS) pcie_rx_gbs = rx_kb / 1e6;
            if (nvml.device_get_pcie_throughput(nvml.dev, 0 /*TX*/, &tx_kb) == NVML_SUCCESS) pcie_tx_gbs = tx_kb / 1e6;
        }
    }

    const uint64_t vram_limit = config.vram_budget ? std::min(config.vram_budget, vram_total) : vram_total;
    const uint64_t combined_budget = vram_limit + (config.ram_budget ? config.ram_budget : hm.ram_total);
    const uint64_t engine_footprint = vram_used + hm.proc_rss;

    std::lock_guard lock(guard);
    peak_vram = std::max(peak_vram, vram_used);
    peak_footprint = std::max(peak_footprint, engine_footprint);

    const bool ram_low = hm.ram_avail < (2ull << 30);
    const bool vram_tight = vram_used + (256ull << 20) > vram_limit;
    pressure = ram_low || vram_tight;

    const int m = mode.load();
    const bool video_active = (nvdec_util >= 2.0) || (nvenc_util >= 5.0);
    const int target = (m == 0) ? 100 : (m == 1 ? (video_active ? 82 : 95) : (video_active ? 70 : 80));

    static double ema = gpu_util;
    ema = 0.65 * ema + 0.35 * gpu_util;
    const double err = ema - target;
    const int next_pause = std::clamp(delay_us.load() + int((err > 0 ? 15 : 6) * err), 0, m == 1 ? 1200 : 2800);
    delay_us = (m == 0) ? 0 : (has_nvml ? next_pause : 0);

    const char * press_str = ram_low ? "critical" : (hm.ram_avail < (4ull << 30) ? "warning" : "normal");

    gpu_json = {
        {"model", gpu_name_cached},
        {"backend", "CUDA"},
        {"compute_capability", std::to_string(sm_major_cached) + "." + std::to_string(sm_minor_cached)},
        {"device_util_pct", has_nvml ? Json(gpu_util) : Json(nullptr)},
        {"renderer_util_pct", has_nvml ? Json(mem_util) : Json(nullptr)},
        {"tiler_util_pct", has_nvml ? Json(nvdec_util) : Json(nullptr)},
        {"nvdec_util_pct", has_nvml ? Json(nvdec_util) : Json(nullptr)},
        {"nvenc_util_pct", has_nvml ? Json(nvenc_util) : Json(nullptr)},
        {"temp_c", has_nvml ? Json(temp_c) : Json(nullptr)},
        {"power_w", has_nvml ? Json(power_w) : Json(nullptr)},
        {"power_limit_w", has_nvml ? Json(power_limit_w) : Json(nullptr)},
        {"pcie_rx_gbs", has_nvml ? Json(pcie_rx_gbs) : Json(nullptr)},
        {"pcie_tx_gbs", has_nvml ? Json(pcie_tx_gbs) : Json(nullptr)},
        {"vram_used_bytes", vram_used},
        {"vram_total_bytes", vram_total},
        {"vram_free_bytes", vram_free},
        {"vram_budget_bytes", vram_limit},
        {"vram_peak_bytes", peak_vram},
        {"recovery_count", 0},
        {"governor_mode", modes[m]},
        {"governor_state", delay_us.load() ? "yielding" : (video_active && m ? "pacing" : "nominal")},
        {"target_util_pct", target},
        {"active_compositor_detected", video_active},
        {"inter_commit_yield_us", delay_us.load()}
    };

    mem_json = {
        {"soft_target_bytes", vram_limit > (512ull << 20) ? (vram_limit - (512ull << 20)) : vram_limit},
        {"hard_limit_bytes", combined_budget},
        {"vram_budget_bytes", vram_limit},
        {"vram_used_bytes", vram_used},
        {"vram_total_bytes", vram_total},
        {"vram_free_bytes", vram_free},
        {"host_total_ram_bytes", hm.ram_total},
        {"host_used_ram_bytes", hm.ram_used},
        {"host_avail_ram_bytes", hm.ram_avail},
        {"phys_footprint_bytes", engine_footprint},
        {"peak_phys_footprint_bytes", peak_footprint},
        {"rss_bytes", hm.proc_rss},
        {"private_bytes", hm.proc_private},
        {"swap_used_bytes", hm.swap_used},
        {"swap_delta_bytes", static_cast<int64_t>(hm.swap_used) - swap0},
        {"memory_pressure", press_str},
        {"disk_read_bytes", hm.disk_read_bytes}
    };
}
} // namespace

GpuCaps probe_hardware() {
    GpuCaps caps{};
    const HostMemSample hm = read_host_mem();
    caps.host_ram_total_bytes = hm.ram_total;
    caps.host_ram_avail_bytes = hm.ram_avail;

    NvmlApi tmp;
    if (tmp.init(0)) {
        caps.nvml_available = true;
        char name_buf[128]{};
        if (tmp.device_get_name && tmp.device_get_name(tmp.dev, name_buf, sizeof(name_buf)) == NVML_SUCCESS) {
            caps.name = name_buf;
        }
        nvmlMemory_t m{};
        if (tmp.device_get_memory_info && tmp.device_get_memory_info(tmp.dev, &m) == NVML_SUCCESS) {
            caps.vram_total_bytes = m.total;
            caps.vram_free_bytes = m.free;
        }
        int maj = 8, min = 9;
        if (tmp.device_get_cuda_compute_cap && tmp.device_get_cuda_compute_cap(tmp.dev, &maj, &min) == NVML_SUCCESS) {
            caps.cuda_sm_major = maj;
            caps.cuda_sm_minor = min;
        }
        tmp.close();
    }
    return caps;
}

bool governor(const std::string & value) {
    std::lock_guard lock(guard);
    for (int i = 0; i < 3; i++) {
        if (value == modes[i]) {
            mode = i;
            delay_us = 0;
            return true;
        }
    }
    return false;
}

void start_governor(const std::string & value) {
    require(governor(value), "expected auto, strict or off");
    if (nvml.init(0)) {
        char name_buf[128]{};
        if (nvml.device_get_name && nvml.device_get_name(nvml.dev, name_buf, sizeof(name_buf)) == NVML_SUCCESS) {
            gpu_name_cached = name_buf;
        }
        int maj = 8, min = 9;
        if (nvml.device_get_cuda_compute_cap && nvml.device_get_cuda_compute_cap(nvml.dev, &maj, &min) == NVML_SUCCESS) {
            sm_major_cached = maj;
            sm_minor_cached = min;
        }
    }
    poll_once();
    stop_flag = false;
    sampler = std::thread([] {
        while (!stop_flag.load()) {
            auto next = Clock::now() + std::chrono::milliseconds(50);
            poll_once();
            std::this_thread::sleep_until(next);
        }
    });
}

void stop_governor() {
    stop_flag = true;
    if (sampler.joinable()) sampler.join();
    nvml.close();
}

void sample(Json & j) {
    std::lock_guard lock(guard);
    j["gpu_governor"] = gpu_json;
    j["memory_budget"] = mem_json;
}
} // namespace lenano

using namespace lenano;

extern "C" bool ln_admit(size_t /*bytes*/) {
    return true;
}

extern "C" void ln_pace() {
    const int us = delay_us.load(std::memory_order_relaxed);
    if (us > 0) {
        std::this_thread::sleep_for(std::chrono::microseconds(us));
    }
}

extern "C" size_t ln_pin_budget_bytes() {
    return config.pin_ram_bytes;
}
