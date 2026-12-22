#include "lenano/http.hpp"
#include "lenano/runtime.hpp"
#include <fstream>

namespace lenano {
Response route(const std::string & method, const std::string & path, const std::string & body,
               const std::string & key, bool api_ok, bool ready) {
    const bool get = method == "GET";
    const bool health = path == "/health" || path == "/v1/health";
    const bool stats = path == "/telemetry" || path == "/v1/telemetry";
    const bool monitor = path == "/monitor" || path == "/dashboard";
    const bool read_only = !config.monitor_key.empty() && key == config.monitor_key;
    if (read_only && !(get && (health || stats || monitor))) {
        return {403, R"({"error":"monitor key is read-only"})"};
    }
    if (!api_ok && !read_only && path != "/" && path != "/favicon.svg") {
        return {401, R"({"error":"authentication required"})"};
    }
    if (get && (health || stats)) {
        static std::mutex lock;
        static std::string cache;
        static auto last = Clock::now();
        std::lock_guard guard(lock);
        if (stats && !cache.empty() && elapsed(last) < 0.25) return {200, cache};
        Json j;
        telemetry(j, ready, health);
        if (health) return {j["ok"] == true ? 200 : 503, j.dump()};
        cache = j.dump();
        last = Clock::now();
        return {200, cache};
    }
    if (get && (path == "/" || monitor)) {
        std::ifstream f(config.dashboard, std::ios::binary);
        if (!f) return {503, R"({"error":"dashboard unavailable"})"};
        return {200, std::string(std::istreambuf_iterator<char>(f), {}), "text/html; charset=utf-8"};
    }
    if (get && path == "/favicon.svg") {
        return {200, R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 32 32"><rect width="32" height="32" rx="7" fill="#180a0c"/><path fill="#ef4444" d="M6 5h5.5v16.5H26V27H6z"/><rect x="17" y="6" width="8" height="8" rx="2" fill="#f87171"/></svg>)", "image/svg+xml"};
    }
    if (method == "POST" && path == "/v1/governor") {
        auto j = Json::parse(body, nullptr, false);
        if (!j.is_object() || !j.contains("mode") || !j["mode"].is_string() || !governor(j["mode"].get<std::string>())) {
            return {400, R"({"error":"expected mode auto, strict or off"})"};
        }
        return {200, Json{{"ok", true}, {"mode", j["mode"]}}.dump()};
    }
    if (method == "POST" && path == "/v1/context") {
        auto j = Json::parse(body, nullptr, false);
        size_t target = 0;
        if (j.is_object() && j.contains("context_limit") && j["context_limit"].is_number_unsigned()) {
            target = j["context_limit"].get<size_t>();
        } else if (j.is_object() && j.contains("context") && j["context"].is_number_unsigned()) {
            target = j["context"].get<size_t>();
        }
        if (target != 32768 && target != 65536 && target != 131072 && target != 262144 && target != 524288) {
            return {400, R"({"error":"expected context_limit 32768, 65536, 131072, 262144, or 524288"})"};
        }
        const bool changed = (target != config.context);
        if (!request_context(target)) return {500, R"({"error":"context reload unavailable"})"};
        return {changed ? 202 : 200, Json{{"ok", true}, {"restarting", changed}, {"context_limit", target}}.dump()};
    }
    if (get && (path == "/v1/models" || path == "/v1/models/" + config.model)) {
        Json model = {
            {"id", config.model},
            {"object", "model"},
            {"owned_by", "lenano-cuda"},
            {"context_length", config.context},
            {"vision", config.vision},
            {"mtp_depth", config.depth}
        };
        if (path == "/v1/models") return {200, Json{{"object", "list"}, {"data", Json::array({model})}}.dump()};
        return {200, model.dump()};
    }
    if (method == "POST" && (path == "/v1/chat/completions" || path == "/v1/responses")) {
        return {};
    }
    return {404, R"({"error":"unknown endpoint"})"};
}
} // namespace lenano
