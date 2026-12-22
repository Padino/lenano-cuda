#include "lenano/runtime.hpp"
#include <algorithm>
#include <array>
#include <deque>
#include <mutex>
#include <vector>

namespace lenano {
namespace {
constexpr int kMaxLayers = 64;

struct LayerStats {
    int layer_id = -1;
    int resident = 0;
    uint64_t hits = 0;
    uint64_t misses = 0;
    uint64_t cpu_misses = 0;
    uint64_t rows = 0;
    std::deque<double> times;
};

struct Event {
    uint64_t hits;
    uint64_t misses;
};

struct MoeState {
    std::mutex mutex;
    size_t arena_bytes = 0;
    size_t expert_bytes = 0;
    size_t pinned_bytes = 0;
    int total_slots = 0;
    int n_layers = 28;
    int n_experts_per_layer = 512;
    bool direct_io = false;
    bool in_graph = true;

    uint64_t hits_total = 0;
    uint64_t misses_total = 0;
    uint64_t cpu_misses_total = 0;
    uint64_t bytes_uploaded = 0;
    uint64_t direct_io_bytes = 0;

    std::array<LayerStats, kMaxLayers> layers{};
    std::deque<Event> recent;
    std::deque<double> batch_times;
    Clock::time_point started = Clock::now();
    Clock::time_point last_sample = Clock::now();
    uint64_t prev_bytes = 0;
    uint64_t prev_dio_bytes = 0;
    double live_gbs = 0.0;
    double peak_gbs = 0.0;
    double dio_live_gbs = 0.0;
    double dio_peak_gbs = 0.0;
};

std::unique_ptr<MoeState> moe;

Json percentile(const std::deque<double> & times, double q) {
    if (times.empty()) return nullptr;
    auto values = times;
    auto mid = values.begin() + static_cast<size_t>(q * (values.size() - 1));
    std::nth_element(values.begin(), mid, values.end());
    return *mid;
}
} // namespace

void start_moe_telemetry() {
    moe = std::make_unique<MoeState>();
}

void stop_moe_telemetry() {
    moe.reset();
}

void moe_snapshot(Json & j) {
    if (!moe) return;
    auto & m = *moe;
    std::lock_guard lock(m.mutex);

    Json layer_arr = Json::array();
    int total_resident = 0;
    const int quota_est = m.n_layers > 0 ? (m.total_slots / m.n_layers) : 0;
    for (int i = 0; i < kMaxLayers; i++) {
        const auto & l = m.layers[i];
        if (l.layer_id < 0) continue;
        total_resident += l.resident;
        layer_arr.push_back({
            {"layer", l.layer_id},
            {"resident", l.resident},
            {"quota", quota_est},
            {"hit_rate", ratio(double(l.hits), double(l.hits + l.misses))},
            {"avg_cold_k", ratio(double(l.misses), double(l.rows))},
            {"nvme_p50_ms", percentile(l.times, 0.5)},
            {"nvme_p95_ms", percentile(l.times, 0.95)}
        });
    }

    uint64_t wh = 0, wm = 0;
    for (const auto & e : m.recent) {
        wh += e.hits;
        wm += e.misses;
    }

    const double dt = elapsed(m.last_sample);
    if (dt > 0.2) {
        m.live_gbs = double(m.bytes_uploaded - m.prev_bytes) / dt / 1e9;
        m.peak_gbs = std::max(m.peak_gbs, m.live_gbs);
        m.dio_live_gbs = double(m.direct_io_bytes - m.prev_dio_bytes) / dt / 1e9;
        m.dio_peak_gbs = std::max(m.dio_peak_gbs, m.dio_live_gbs);
        m.prev_bytes = m.bytes_uploaded;
        m.prev_dio_bytes = m.direct_io_bytes;
        m.last_sample = Clock::now();
    }

    const int total_experts = m.n_layers * m.n_experts_per_layer;
    j["moe_cache"] = {
        {"policy", m.in_graph ? "cuda_in_graph_crf" : "cuda_host_crf"},
        {"arena_bytes", m.arena_bytes},
        {"pinned_ram_bytes", m.pinned_bytes},
        {"resident_experts", total_resident > 0 ? total_resident : m.total_slots},
        {"capacity_slots", m.total_slots},
        {"total_experts", total_experts},
        {"hit_rate_window", ratio(double(wh), double(wh + wm))},
        {"hit_rate_lifetime", ratio(double(m.hits_total), double(m.hits_total + m.misses_total))},
        {"hits_window", wh},
        {"misses_window", wm},
        {"cpu_misses_total", m.cpu_misses_total},
        {"cpu_share_target", config.cpu_share},
        {"in_graph", m.in_graph},
        {"layers", layer_arr}
    };

    j["nvme_stream"] = {
        {"direct_io_active", m.direct_io},
        {"f_nocache_enforced", m.direct_io},
        {"zero_copy_mtlbuffer", false},
        {"cuda_pinned_dma", m.pinned_bytes > 0},
        {"pinned_ram_bytes", m.pinned_bytes},
        {"io_threads", 8},
        {"ceiling_gbs", m.direct_io ? 7.3 : 24.0},
        {"live_gbs", m.live_gbs},
        {"peak_gbs", m.peak_gbs},
        {"dio_live_gbs", m.dio_live_gbs},
        {"dio_peak_gbs", m.dio_peak_gbs},
        {"queue_depth", 0},
        {"batch_lat_p50_ms", percentile(m.batch_times, 0.5)},
        {"batch_lat_p95_ms", percentile(m.batch_times, 0.95)},
        {"batch_lat_p99_ms", percentile(m.batch_times, 0.99)},
        {"bytes_read_total", m.bytes_uploaded},
        {"dio_bytes_read_total", m.direct_io_bytes},
        {"ubc_bloat_bytes", 0}
    };
}
} // namespace lenano

using namespace lenano;

extern "C" void ln_moe_init(size_t arena_bytes, int total_slots, int n_layers, int n_experts_per_layer,
                            size_t expert_bytes, size_t pinned_bytes, bool direct_io, bool in_graph) {
    if (!moe) return;
    std::lock_guard lock(moe->mutex);
    moe->arena_bytes = arena_bytes;
    moe->total_slots = total_slots;
    if (n_layers > 0) moe->n_layers = n_layers;
    if (n_experts_per_layer > 0) moe->n_experts_per_layer = n_experts_per_layer;
    if (expert_bytes > 0) moe->expert_bytes = expert_bytes;
    moe->pinned_bytes = pinned_bytes;
    moe->direct_io = direct_io;
    moe->in_graph = in_graph;
}

extern "C" void ln_moe_report(int layer, uint64_t hits, uint64_t misses, uint64_t cpu_misses,
                              uint64_t bytes_uploaded, uint64_t direct_io_bytes,
                              int resident_slots, double batch_ms, bool /*is_prefill*/) {
    if (!moe) return;
    std::lock_guard lock(moe->mutex);
    moe->hits_total += hits;
    moe->misses_total += misses;
    moe->cpu_misses_total += cpu_misses;
    moe->bytes_uploaded += bytes_uploaded;
    moe->direct_io_bytes += direct_io_bytes;
    moe->recent.push_back({hits, misses});
    if (moe->recent.size() > 1024) moe->recent.pop_front();
    if (batch_ms > 0.0) {
        moe->batch_times.push_back(batch_ms);
        if (moe->batch_times.size() > 512) moe->batch_times.pop_front();
    }
    if (layer >= 0 && layer < kMaxLayers) {
        auto & l = moe->layers[layer];
        l.layer_id = layer;
        if (resident_slots >= 0) l.resident = resident_slots;
        l.hits += hits;
        l.misses += misses;
        l.cpu_misses += cpu_misses;
        l.rows += 1;
        if (batch_ms > 0.0) {
            l.times.push_back(batch_ms);
            if (l.times.size() > 256) l.times.pop_front();
        }
    }
}
