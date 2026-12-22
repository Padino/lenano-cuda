#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
bool ln_enabled(void);
bool ln_admit(size_t bytes);
void ln_pace(void);
size_t ln_pin_budget_bytes(void);
void ln_moe_init(size_t arena_bytes, int total_slots, int n_layers, int n_experts_per_layer,
                 size_t expert_bytes, size_t pinned_bytes, bool direct_io, bool in_graph);
void ln_moe_report(int layer, uint64_t hits, uint64_t misses, uint64_t cpu_misses,
                   uint64_t bytes_uploaded, uint64_t direct_io_bytes,
                   int resident_slots, double batch_ms, bool is_prefill);
void ln_progress(bool responses, int64_t start, size_t prompt, size_t prompt_total,
                 size_t reused, size_t output, size_t used,
                 double ttft, double prefill, double decode, bool done);
void ln_verify(int proposed, int accepted);
int ln_depth(void);
void ln_vision(int phase, double ms);
#ifdef __cplusplus
}
#endif
