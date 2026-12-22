#include "lenano/runtime.hpp"
#include "ggml-cuda.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace lenano {
Config config;
std::atomic<int> depth{};
std::atomic<bool> decoding{};

namespace {
std::vector<std::string> saved_argv;
std::string exe_path;
std::atomic<size_t> pending_context{0};
}

bool request_context(size_t tokens) {
    if (tokens != 32768 && tokens != 65536 && tokens != 131072 && tokens != 262144 && tokens != 524288) return false;
    if (tokens == config.context) return true;
    if (exe_path.empty()) return false;
    size_t expected = 0;
    if (!pending_context.compare_exchange_strong(expected, tokens)) {
        pending_context.store(tokens);
        return true;
    }
    std::thread([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
#ifdef _WIN32
        std::raise(SIGINT);
#else
        ::kill(::getpid(), SIGTERM);
#endif
    }).detach();
    return true;
}
} // namespace lenano

using namespace lenano;
int llama_server(int, char **);
extern "C" bool ln_enabled() { return true; }

namespace {
std::string get_env(const char * key) {
    const char * s = std::getenv(key);
    return s ? std::string(s) : std::string();
}

void set_env_var(const char * key, const std::string & val) {
#ifdef _WIN32
    _putenv_s(key, val.c_str());
#else
    setenv(key, val.c_str(), 1);
#endif
}

double parse_number(const std::string & s) {
    double val = 0;
    auto r = std::from_chars(s.data(), s.data() + s.size(), val);
    require(r.ec == std::errc{} && r.ptr == s.data() + s.size() && std::isfinite(val), "invalid numeric option: " + s);
    return val;
}

std::string resolve_exe(const char * argv0) {
#ifdef _WIN32
    char buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return std::string(buf, n);
#else
    char buf[4096]{};
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) return std::string(buf, size_t(n));
#endif
    return argv0 ? std::string(argv0) : std::string();
}

int detect_physical_cores() {
    unsigned hw = std::thread::hardware_concurrency();
    if (hw == 0) return 6;
    // On desktop x86_64 with SMT/HT (e.g., Ryzen 5 7600X = 6c/12t), physical cores perform best on MoE CPU matvec
    return std::max(4, std::min(16, int(hw / 2)));
}

std::string infer_quant_name(const std::string & path) {
    std::string up = path;
    for (auto & c : up) c = char(std::toupper(static_cast<unsigned char>(c)));
    if (up.find("IQ3_XXS") != std::string::npos) return "IQ3_XXS";
    if (up.find("APEX-I-MINI") != std::string::npos) return "APEX-I-Mini";
    if (up.find("MXFP4") != std::string::npos) return "MXFP4_MOE";
    if (up.find("Q3_K_XL") != std::string::npos) return "Q3_K_XL";
    if (up.find("Q3_K_M") != std::string::npos) return "Q3_K_M";
    return "GGUF";
}

fs::path find_default_model(const fs::path & home) {
    const std::vector<fs::path> candidates = {
        home / "models/nemochonk-iq3_xxs/NemoChonk-Nano-95B-A7B-Preview-Uncensored-IQ3_XXS.gguf",
        home / "models/NemoChonk-Nano-95B-A7B-Preview-Uncensored-IQ3_XXS.gguf",
        home / "models/NemoChonk-Nano-95B-A7B-Uncensored-APEX-I-Mini.gguf",
        home / "models/NemoChonk-Nano-95B-A7B-Heretic-IQ3_XXS.gguf",
        home / "models/nemochonk-mxfp4/NemoChonk-Nano-95B-A7B-Heretic-MXFP4_MOE-00001-of-00002.gguf"
    };
    for (const auto & p : candidates) {
        if (fs::exists(p)) return p;
    }
    return candidates.front();
}

#ifdef _WIN32
std::string quote_win_arg(const std::string & arg) {
    if (arg.find_first_of(" \t\"") == std::string::npos) return arg;
    std::string out = "\"";
    for (char c : arg) {
        if (c == '"') out += "\\\"";
        else out += c;
    }
    out += "\"";
    return out;
}
#endif
} // namespace

int main(int argc, char ** argv) try {
    exe_path = resolve_exe(argc > 0 ? argv[0] : "");
    saved_argv.clear();
    for (int i = 0; i < argc; i++) saved_argv.emplace_back(argv[i]);

    // Resolve home directory: LENANO_HOME env > parent of executable bin/ > compile-time LENANO_HOME
    fs::path home = get_env("LENANO_HOME");
    if (home.empty() && !exe_path.empty()) {
        fs::path exe_dir = fs::path(exe_path).parent_path();
        if (fs::exists(exe_dir / "web/dashboard.html")) home = exe_dir;
        else if (fs::exists(exe_dir.parent_path() / "web/dashboard.html")) home = exe_dir.parent_path();
        else if (fs::exists(exe_dir.parent_path().parent_path() / "web/dashboard.html")) home = exe_dir.parent_path().parent_path();
    }
    if (home.empty()) home = LENANO_HOME;

    std::string model = get_env("LENANO_MODEL");
    if (model.empty()) model = find_default_model(home).string();
    std::string projector = (home / "models/mmproj-NemoChonk-Nano-95B-A7B-Heretic-BF16.gguf").string();
    config.dashboard = (home / "web/dashboard.html").string();
    config.monitor_key = get_env("LENANO_MONITOR_KEY");

    std::string host = "127.0.0.1", port = "8080", mode = "auto";
    std::string api = get_env("LENANO_API_KEY");
    std::string cors = get_env("LENANO_CORS_ORIGINS");
    if (cors.empty()) cors = "localhost";
    std::string dio_override = get_env("LENANO_DIRECT_IO"); // "", "0", "1"

    int ub = 1024;
    int cache_ram_mib = 512;
    int ctx_checkpoints = 4;
    int cache_disk_mib = 4096;
    bool enable_disk_cache = true;
    int gpu_layers = 99;
    int n_cpu_moe = -1; // -1 = use --cpu-moe + dynamic --moe-cache-mib (best for 12-16 GB VRAM)

    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        auto value = [&]() { require(++i < argc, "missing value for " + arg); return std::string(argv[i]); };
        if (arg == "--help" || arg == "-h") {
            std::cout << "lenano-cuda-server [-m MODEL.gguf] [--alias NAME] [-c 65536|131072|262144]\n"
                      << "  [--vram-budget-gb GB] [--moe-cache-mib MiB] [--moe-cache-cpu-share 0..1]\n"
                      << "  [--pin-ram-mib MiB] [--load-mode auto|mmap|dio] [--direct-io 0|1]\n"
                      << "  [--gpu-governor auto|strict|off] [--kv-fp8|--kv-q8] [-t THREADS] [-ub N]\n"
                      << "  [--mtp-depth 0..3] [--mmproj FILE|--vision|--no-vision]\n"
                      << "  [--host HOST] [--port PORT] [--api-key KEY] [--monitor-key KEY] [--cors-origins ORIGINS]\n";
            const int cuda_devices = ggml_backend_cuda_get_device_count();
            const GpuCaps caps = probe_hardware();
            std::cout << "CUDA devices: " << cuda_devices << "\n"
                      << "NVML: " << (caps.nvml_available ? "available" : "unavailable");
            if (caps.nvml_available) {
                std::cout << " (" << caps.name << ", SM " << caps.cuda_sm_major << '.'
                          << caps.cuda_sm_minor << ", " << (caps.vram_total_bytes >> 20) << " MiB VRAM)";
            }
            std::cout << '\n';
            return 0;
        }
        else if (arg == "--model" || arg == "-m") model = value();
        else if (arg == "--alias") config.model = value();
        else if (arg == "--dashboard") config.dashboard = value();
        else if (arg == "--mmproj") { projector = value(); config.vision = true; }
        else if (arg == "--vision") config.vision = true;
        else if (arg == "--no-vision") config.vision = false;
        else if (arg == "--gpu-governor") mode = value();
        else if (arg == "--api-key") api = value();
        else if (arg == "--monitor-key") config.monitor_key = value();
        else if (arg == "--cors-origins") cors = value();
        else if (arg == "--host") host = value();
        else if (arg == "--port") port = value();
        else if (arg == "--load-mode") config.load_mode = value();
        else if (arg == "--direct-io") dio_override = value();
        else if (arg == "--kv-fp8") config.kv_fp8 = true;
        else if (arg == "--kv-q8") config.kv_fp8 = false;
        else if (arg == "--vram-budget-gb") {
            auto v = parse_number(value());
            require(v >= 6.0 && v <= 96.0, "expected vram-budget-gb 6..96");
            config.vram_budget = static_cast<size_t>(v * double(1ull << 30));
        }
        else if (arg == "--moe-cache-mib") {
            auto v = parse_number(value());
            require(v >= 0 && v <= 65536 && v == int(v), "expected moe-cache-mib 0..65536");
            config.moe_cache_mib = int(v);
        }
        else if (arg == "--moe-cache-cpu-share") {
            auto v = parse_number(value());
            require(v >= 0.0 && v <= 1.0, "expected moe-cache-cpu-share 0..1");
            config.cpu_share = v;
        }
        else if (arg == "--pin-ram-mib") {
            auto v = parse_number(value());
            require(v >= 0 && v <= 131072, "invalid pin-ram-mib");
            config.pin_ram_bytes = static_cast<size_t>(v) << 20;
        }
        else if (arg == "--n-cpu-moe") {
            auto v = parse_number(value());
            require(v >= 0 && v <= 40 && v == int(v), "invalid n-cpu-moe");
            n_cpu_moe = int(v);
        }
        else if (arg == "-t" || arg == "--threads") {
            auto v = parse_number(value());
            require(v >= 1 && v <= 128 && v == int(v), "invalid threads");
            config.threads = int(v);
        }
        else if (arg == "--mtp-depth") {
            auto v = parse_number(value());
            require(v >= 0 && v <= 3 && v == int(v), "expected depth 0..3");
            config.depth = int(v);
        }
        else if (arg == "--cache-ram") {
            auto v = parse_number(value());
            require(v >= 0 && v <= 4096 && v == int(v), "expected cache-ram 0..4096");
            cache_ram_mib = int(v);
        }
        else if (arg == "--ctx-checkpoints") {
            auto v = parse_number(value());
            require(v >= 0 && v <= 16 && v == int(v), "expected ctx-checkpoints 0..16");
            ctx_checkpoints = int(v);
        }
        else if (arg == "--no-cache-disk") enable_disk_cache = false;
        else if (arg == "-ub" || arg == "--ubatch-size") {
            auto v = parse_number(value());
            require(v >= 64 && v <= 4096 && v == int(v), "invalid ubatch");
            ub = int(v);
        }
        else if (arg == "-c" || arg == "--ctx-size") {
            auto v = parse_number(value());
            require(v >= 1024 && v <= 1048576 && v == int(v) && int(v) % 256 == 0, "expected context multiple of 256");
            config.context = static_cast<size_t>(v);
        }
        else if (arg == "-ngl") {
            gpu_layers = int(parse_number(value()));
        }
        else throw std::invalid_argument("unknown option " + arg);
    }

    require(!api.empty() || host == "127.0.0.1" || host == "::1", "non-loopback requires an API key");
    require(config.monitor_key.empty() || config.monitor_key != api, "keys must differ");
    require(fs::exists(model), "missing model file: " + model);

    config.quant = infer_quant_name(model);
    if (config.threads <= 0) config.threads = detect_physical_cores();
    depth = config.depth;

    // Auto-probe GPU VRAM & Host RAM so Lenano-CUDA adapts cleanly to RTX 4070 (12 GB), RTX 4070 Ti Super (16 GB), etc.
    const GpuCaps caps = probe_hardware();
    const uint64_t detected_vram = caps.vram_total_bytes ? caps.vram_total_bytes : (12ull << 30);
    const uint64_t effective_vram = config.vram_budget ? std::min<uint64_t>(config.vram_budget, detected_vram) : detected_vram;
    config.vram_budget = effective_vram;
    config.ram_budget = caps.host_ram_total_bytes;

    // Calculate optimal VRAM MoE cache budget:
    //   Trunk (~5.15 GiB Q8_0 on Xylolabs IQ3_XXS / ~4.0 GiB on APEX-I-Mini)
    //   + Hybrid KV cache (~5.4 KB/tok -> 350 MiB @ 64K, 700 MiB @ 128K, 1.4 GiB @ 256K)
    //   + Recurrent GDP state (~56 MiB)
    //   + CUDA compute scratch + WDDM desktop headroom (~1.65 GiB on Windows, ~0.9 GiB on Linux)
    if (config.moe_cache_mib < 0) {
        const bool compact = (config.quant == "APEX-I-Mini");
        const uint64_t trunk_est = compact ? (4100ull << 20) : (5200ull << 20);
        const uint64_t kv_est = (config.context * (config.kv_fp8 ? 5120ull : 5440ull)) + (64ull << 20);
#ifdef _WIN32
        const uint64_t overhead = 1750ull << 20; // CUDA context + compute buffer + WDDM video/desktop margin
#else
        const uint64_t overhead = 1050ull << 20;
#endif
        const uint64_t fixed_vram = trunk_est + kv_est + overhead;
        const uint64_t avail_vram = effective_vram > fixed_vram ? (effective_vram - fixed_vram) : (1536ull << 20);
        config.moe_cache_mib = int(std::max<uint64_t>(1024, avail_vram >> 20));
    }

    // Optimal safe pinned RAM budget on Windows WDDM vs Linux (avoiding pagefile thrash)
    if (config.pin_ram_bytes == 0 && caps.host_ram_total_bytes > 0) {
#ifdef _WIN32
        // Windows WDDM allows pinning up to ~48% of total physical RAM cleanly when RAM is available
        const uint64_t wddm_cap = uint64_t(double(caps.host_ram_total_bytes) * 0.46);
        const uint64_t free_cap = caps.host_ram_avail_bytes > (3584ull << 20) ? (caps.host_ram_avail_bytes - (3584ull << 20)) : 0;
        config.pin_ram_bytes = std::min(wddm_cap, free_cap);
#else
        const uint64_t linux_cap = uint64_t(double(caps.host_ram_total_bytes) * 0.68);
        const uint64_t free_cap = caps.host_ram_avail_bytes > (4096ull << 20) ? (caps.host_ram_avail_bytes - (4096ull << 20)) : 0;
        config.pin_ram_bytes = std::min(linux_cap, free_cap);
#endif
    }

    if (!dio_override.empty()) {
        set_env_var("LLAMA_MOE_CACHE_DIRECT_IO", dio_override);
    }

    std::cerr << "[Lenano-CUDA] GPU=" << caps.name
              << " (SM " << caps.cuda_sm_major << "." << caps.cuda_sm_minor
              << ", VRAM=" << (detected_vram >> 20) << " MiB, budget=" << (effective_vram >> 20) << " MiB)"
              << " | HostRAM=" << (caps.host_ram_total_bytes >> 20) << " MiB (avail=" << (caps.host_ram_avail_bytes >> 20) << " MiB)"
              << " | MoE VRAM Cache=" << config.moe_cache_mib << " MiB"
              << " | PinBudget=" << (config.pin_ram_bytes >> 20) << " MiB"
              << " | CPUShare=" << config.cpu_share
              << " | Threads=" << config.threads
              << " | Ctx=" << config.context
              << " | Quant=" << config.quant << "\n";

    const std::string kv_type = config.kv_fp8 ? "f8_e4m3" : "q8_0";
    std::vector<std::string> args = {
        argv[0], "-m", model,
        "--host", host, "--port", port,
        "--alias", config.model,
        "--fit", "off",
        "--load-mode", config.load_mode,
        "--no-repack",
        "-ngl", std::to_string(gpu_layers),
        "-np", "1",
        "-t", std::to_string(config.threads),
        "-tb", std::to_string(std::min(16, config.threads * 2)),
        "-fa", "on",
        "-ctk", kv_type, "-ctv", kv_type,
        "-c", std::to_string(config.context),
        "-b", "2048", "-ub", std::to_string(ub),
        "--no-warmup", "--no-context-shift",
        "--cache-ram", std::to_string(cache_ram_mib),
        "--ctx-checkpoints", std::to_string(ctx_checkpoints),
        "--cors-origins", cors,
        "--offline", "--no-ui", "--jinja", "--special"
    };

    if (n_cpu_moe >= 0) {
        args.insert(args.end(), {"--n-cpu-moe", std::to_string(n_cpu_moe)});
    } else {
        args.push_back("--cpu-moe");
    }
    if (config.moe_cache_mib > 0) {
        args.insert(args.end(), {
            "--moe-cache-mib", std::to_string(config.moe_cache_mib),
            "--moe-cache-cpu-share", std::to_string(config.cpu_share)
        });
    }

    if (enable_disk_cache && cache_ram_mib > 0) {
        const auto cache_dir = home / "cache/prompt-cache";
        std::error_code ec;
        fs::create_directories(cache_dir, ec);
        if (!ec && fs::is_directory(cache_dir)) {
            args.insert(args.end(), {
                "--cache-disk", cache_dir.string(),
                "--cache-disk-max-size", std::to_string(cache_disk_mib),
                "--cache-disk-min-tokens", "1024"
            });
        }
    }
    if (!api.empty()) args.insert(args.end(), {"--api-key", api});
    if (config.depth > 0) {
        args.insert(args.end(), {
            "--spec-type", "draft-mtp",
            "--spec-draft-n-max", std::to_string(config.depth),
            "--spec-draft-p-min", "0"
        });
    }
    if (config.vision && fs::exists(projector)) {
        args.insert(args.end(), {"--mmproj", projector});
    }

    std::vector<char *> raw;
    raw.reserve(args.size() + 1);
    for (auto & a : args) raw.push_back(a.data());
    raw.push_back(nullptr);

    start_moe_telemetry();
    start_governor(mode);
    const int result = llama_server(int(args.size()), raw.data());
    stop_governor();
    stop_moe_telemetry();

    if (size_t next_ctx = pending_context.load(); next_ctx != 0 && !exe_path.empty()) {
        std::vector<std::string> next_args;
        bool replaced = false;
        for (size_t i = 0; i < saved_argv.size(); i++) {
            if ((saved_argv[i] == "-c" || saved_argv[i] == "--ctx-size") && i + 1 < saved_argv.size()) {
                next_args.push_back(saved_argv[i]);
                next_args.push_back(std::to_string(next_ctx));
                i++;
                replaced = true;
            } else {
                next_args.push_back(saved_argv[i]);
            }
        }
        if (!replaced) {
            next_args.push_back("-c");
            next_args.push_back(std::to_string(next_ctx));
        }
        std::cerr << "[Lenano-CUDA] Re-executing with context_limit=" << next_ctx << "\n";
#ifdef _WIN32
        std::string cmdline;
        for (size_t i = 0; i < next_args.size(); i++) {
            if (i) cmdline += ' ';
            cmdline += quote_win_arg(next_args[i]);
        }
        STARTUPINFOA si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessA(exe_path.c_str(), cmdline.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
#else
        std::vector<char *> raw_next;
        for (auto & a : next_args) raw_next.push_back(a.data());
        raw_next.push_back(nullptr);
        ::execv(exe_path.c_str(), raw_next.data());
#endif
    }
    return result;
} catch (const std::exception & e) {
    std::cerr << "lenano-cuda-server: " << e.what() << "\n";
    return 1;
}
