#include "lenano/runtime.hpp"
#include <iomanip>
#include <random>
#include <sstream>

namespace lenano {
namespace {
double now() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}
std::string make_uuid() {
    std::random_device rd;
    std::mt19937_64 gen(rd());
    std::uniform_int_distribution<uint64_t> dis;
    uint64_t a = dis(gen), b = dis(gen);
    a = (a & 0xffffffffffff0fffull) | 0x0000000000004000ull;
    b = (b & 0x3fffffffffffffffull) | 0x8000000000000000ull;
    std::ostringstream os;
    os << std::hex << std::setfill('0')
       << std::setw(8) << uint32_t(a >> 32) << '-'
       << std::setw(4) << uint16_t(a >> 16) << '-'
       << std::setw(4) << uint16_t(a) << '-'
       << std::setw(4) << uint16_t(b >> 48) << '-'
       << std::setw(12) << (b & 0xffffffffffffull);
    return os.str();
}

struct Runtime {
    std::mutex lock;
    double start = now(), ttft = 0, decode = 0, prefill = 0;
    std::string id = make_uuid();
    uint64_t request = 0, last = 0, used = 0, prompt = 0, prompt_total = 0, output = 0, reused = 0, seq = 0;
    uint64_t total_in = 0, total_out = 0, steps = 0, proposed = 0, accepted = 0, attempt[3]{}, kept[3]{};
    double request_start = 0;
    bool active = false;
    Json current, recent = Json::array(), events = Json::array();
    Json vision = {
        {"mode", "lazy"}, {"status", "unloaded"}, {"resident", false},
        {"memory_bytes", 0}, {"idle_timeout_s", 0}, {"idle_remaining_s", nullptr},
        {"loads", 0}, {"unloads", 0}, {"encodes", 0}, {"cache_hits", 0},
        {"last_load_ms", nullptr}, {"last_encode_ms", nullptr}, {"last_unload_ms", nullptr}, {"error", nullptr}
    };
    void event(const std::string & kind, const std::string & msg) {
        events.push_back({{"seq", ++seq}, {"ts", now()}, {"level", "info"}, {"kind", kind}, {"msg", msg}});
        if (events.size() > 32) events.erase(events.begin());
    }
} rt;

Json measured(double v) { return v > 0 ? Json(v) : Json(nullptr); }
} // namespace

void telemetry(Json & j, bool ready, bool health) {
    sample(j);
    auto & mem = j["memory_budget"];
    auto & gpu = j["gpu_governor"];
    const uint64_t vram_used = mem.value("vram_used_bytes", uint64_t(0));
    const uint64_t vram_budget = mem.value("vram_budget_bytes", uint64_t(12ull << 30));
    const bool within = vram_used <= vram_budget + (256ull << 20);
    const bool ok = ready && gpu.value("recovery_count", 0) == 0;

    std::lock_guard lock(rt.lock);
    const double time = now();
    const std::string state = !ready ? "loading" : !ok ? "error" : !rt.active ? "idle" : decoding ? "decode" : "prefill";
    const bool prefill_active = rt.active && !decoding && rt.output == 0;
    const uint64_t prefill_loaded = rt.prompt_total > 0 ? std::min<uint64_t>(rt.prompt_total, rt.reused + rt.prompt) : rt.used;
    const double prefill_progress = rt.prompt_total > 0 ? std::min(1.0, double(prefill_loaded) / double(rt.prompt_total)) : (rt.used > 0 ? 1.0 : 0.0);

    Json model = {
        {"id", config.model},
        {"loaded", ready},
        {"context_limit", config.context},
        {"context_presets", Json::array({65536, 131072, 262144})}
    };

    if (health) {
        Json probe = {
            {"ok", ok},
            {"status", !ready ? "loading" : ok ? "ready" : "error"},
            {"engine_state", state},
            {"engine", "lenano-cuda"},
            {"model", model},
            {"uptime_s", time - rt.start},
            {"context", {
                {"used_tokens", rt.used},
                {"capacity_tokens", config.context},
                {"fill_ratio", ratio(double(rt.used), double(config.context))},
                {"prefill_active", prefill_active},
                {"prefill_progress", prefill_progress}
            }},
            {"memory", {
                {"phys_footprint_bytes", mem["phys_footprint_bytes"]},
                {"vram_used_bytes", vram_used},
                {"vram_total_bytes", mem["vram_total_bytes"]},
                {"vram_budget_bytes", vram_budget},
                {"host_used_ram_bytes", mem["host_used_ram_bytes"]},
                {"host_total_ram_bytes", mem["host_total_ram_bytes"]},
                {"budget_soft_bytes", mem["soft_target_bytes"]},
                {"budget_hard_bytes", vram_budget},
                {"within_budget", within},
                {"memory_pressure", mem["memory_pressure"]},
                {"swap_delta_bytes", mem["swap_delta_bytes"]}
            }},
            {"gpu", {
                {"model", gpu["model"]},
                {"device_util_pct", gpu["device_util_pct"]},
                {"nvdec_util_pct", gpu["nvdec_util_pct"]},
                {"temp_c", gpu["temp_c"]},
                {"power_w", gpu["power_w"]},
                {"governor_mode", gpu["governor_mode"]},
                {"recovery_count", gpu["recovery_count"]}
            }}
        };
        j = std::move(probe);
        return;
    }

    j["schema_version"] = 2;
    j["sampled_at"] = time;
    j["instance"] = {
        {"id", rt.id}, {"started_at", rt.start}, {"uptime_s", time - rt.start},
        {"version", "0.2.0-cuda"}, {"engine", "lenano-cuda"}, {"state", state}
    };
    model.update({
        {"quant", config.quant},
        {"moe_layers", 28},
        {"experts_per_layer", 512},
        {"top_k", 10},
        {"cuda_native", true}
    });
    j["model"] = model;
    j["rates"] = {
        {"prefill_tok_s", measured(rt.prefill)},
        {"decode_tok_s", measured(rt.decode)},
        {"effective_tok_s", measured(rt.decode)},
        {"raw_step_s", nullptr},
        {"ttft_last_ms", measured(rt.ttft)},
        {"output_tokens_total", rt.total_out},
        {"prompt_tokens_total", rt.total_in}
    };
    j["prefill"] = {
        {"active", prefill_active},
        {"processed_tokens", rt.prompt},
        {"reused_tokens", rt.reused},
        {"loaded_tokens", prefill_loaded},
        {"total_tokens", rt.prompt_total},
        {"progress", prefill_progress}
    };
    moe_snapshot(j);

    Json pos = Json::array();
    for (int i = 0; i < 3; i++) pos.push_back(ratio(double(rt.kept[i]), double(rt.attempt[i])));
    const double mean_tok = rt.steps ? double(rt.accepted + rt.steps) / double(rt.steps) : 0.0;
    j["mtp"] = {
        {"enabled", config.depth > 0},
        {"depth", ln_depth()},
        {"steps", rt.steps},
        {"proposed_tokens", rt.proposed},
        {"accepted_tokens", rt.accepted},
        {"acceptance_rate", ratio(double(rt.accepted), double(rt.proposed))},
        {"mean_tokens_per_step", ratio(double(rt.accepted + rt.steps), double(rt.steps))},
        {"position_accept_rates", pos},
        {"io_amortization_x", mean_tok > 0 ? Json(mean_tok) : Json(nullptr)}
    };

    // Hybrid KV cache bytes (8 full-attention GQA-1 layers @ head_dim=256 + 32 recurrent GDP layers)
    const size_t kv_per_tok = config.kv_fp8 ? 5120ull : 5440ull;
    const size_t attention = config.context * kv_per_tok;
    const size_t recurrent = 56819712ull;
    const char * kv_mode = config.context >= 262144 ? "hybrid_256k" : (config.context >= 131072 ? "hybrid_128k" : "hybrid_64k");
    const uint64_t free_tokens = config.context > rt.used ? (config.context - rt.used) : 0;
    j["kv_cache"] = {
        {"mode", kv_mode},
        {"capacity_tokens", config.context},
        {"used_tokens", rt.used},
        {"free_tokens", free_tokens},
        {"fill_ratio", ratio(double(rt.used), double(config.context))},
        {"prefix_reused_tokens_last", rt.reused},
        {"prefix_hit_rate", ratio(double(rt.reused), double(rt.prompt + rt.reused))},
        {"full_attn_bytes", attention},
        {"recurrent_state_bytes", recurrent},
        {"total_bytes", attention + recurrent},
        {"kv_quant", config.kv_fp8 ? "f8_e4m3" : "q8_0"}
    };

    const uint64_t arena_bytes = j.contains("moe_cache") ? j["moe_cache"].value("arena_bytes", uint64_t(0)) : 0;
    const uint64_t dense_bytes = 5100000000ull; // ~5.1 GB Q8_0 trunk in VRAM
    const uint64_t accounted = dense_bytes + arena_bytes + attention + recurrent;
    const uint64_t scratch_est = vram_used > accounted ? (vram_used - accounted) : (512ull << 20);
    mem["breakdown_bytes"] = {
        {"dense_and_shared", dense_bytes},
        {"hot_expert_arena", arena_bytes},
        {"kv_cache", attention + recurrent},
        {"mtp_and_scratch", scratch_est},
        {"vision", rt.vision["memory_bytes"]}
    };

    j["vision"] = rt.vision;
    j["vision"]["supported"] = config.vision;
    if (!config.vision) j["vision"]["status"] = "disabled";
    if (rt.active) rt.current["elapsed_s"] = time - rt.request_start;
    j["work"] = {
        {"active_requests", rt.active ? 1 : 0},
        {"queued_requests", nullptr},
        {"requests", rt.active ? Json::array({rt.current}) : Json::array()},
        {"recent", rt.recent}
    };
    j["activity"] = {{"events", rt.events}};
}
} // namespace lenano

using namespace lenano;

extern "C" int ln_depth() { return pressure ? 0 : depth.load(); }

extern "C" void ln_progress(bool responses, int64_t start, size_t prompt, size_t prompt_total,
                            size_t reused, size_t out, size_t used,
                            double ttft, double pp, double tg, bool done) {
    std::lock_guard lock(rt.lock);
    if (rt.last != uint64_t(start)) {
        rt.last = start;
        rt.request++;
        rt.request_start = now();
        rt.active = true;
        rt.output = rt.prompt = 0;
        rt.prompt_total = prompt_total;
        rt.event("request", "Request started");
    }
    rt.total_in += prompt > rt.prompt ? prompt - rt.prompt : 0;
    rt.total_out += out > rt.output ? out - rt.output : 0;
    rt.prompt = prompt;
    if (prompt_total > 0) rt.prompt_total = prompt_total;
    rt.output = out;
    rt.reused = reused;
    rt.used = used;
    if (pp > 0) rt.prefill = pp;
    if (tg > 0) rt.decode = tg;
    if (ttft > 0) rt.ttft = ttft;
    decoding = out > 0 && !done;

    std::ostringstream id;
    id << "req_" << std::setfill('0') << std::setw(4) << rt.request;
    rt.current = {
        {"id", id.str()},
        {"endpoint", responses ? "/v1/responses" : "/v1/chat/completions"},
        {"phase", done ? "done" : out ? "decode" : "prefill"},
        {"prompt_tokens", prompt_total > 0 ? prompt_total : (prompt + reused)},
        {"processed_tokens", prompt},
        {"reused_tokens", reused},
        {"output_tokens", out},
        {"ttft_ms", measured(ttft)},
        {"decode_tok_s", measured(tg)},
        {"elapsed_s", now() - rt.request_start}
    };
    if (done) {
        rt.active = false;
        rt.recent.insert(rt.recent.begin(), rt.current);
        if (rt.recent.size() > 32) rt.recent.erase(rt.recent.end() - 1);
        rt.event("request", "Request finished");
    }
}

extern "C" void ln_verify(int proposed, int accepted) {
    std::lock_guard lock(rt.lock);
    ++rt.steps;
    rt.proposed += proposed;
    rt.accepted += accepted;
    for (int i = 0; i < 3; i++) {
        rt.attempt[i] += proposed > i;
        rt.kept[i] += accepted > i;
    }
}

extern "C" void ln_vision(int phase, double ms) {
    std::lock_guard lock(rt.lock);
    auto & v = rt.vision;
    auto inc = [&](const char * k) { v[k] = v[k].get<int>() + 1; };
    if (phase == 0) { v["status"] = "loading"; v["error"] = nullptr; }
    if (phase == 1) { v["status"] = "resident"; v["resident"] = true; v["memory_bytes"] = 512 << 20; v["last_load_ms"] = ms; inc("loads"); }
    if (phase == 2) { v["status"] = "unloading"; v["last_encode_ms"] = ms; inc("encodes"); }
    if (phase == 3 || phase == -1) {
        if (v["resident"] == true) inc("unloads");
        v["status"] = "unloaded"; v["resident"] = false; v["memory_bytes"] = 0; v["last_unload_ms"] = ms;
        if (phase == -1) v["error"] = "Image encoding failed";
    }
}
