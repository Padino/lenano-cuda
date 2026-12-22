// Lenano CUDA — Native Windows System Tray App
// Zero-dependency Win32 + GDI+ + WinHTTP flyout matching Lenano macOS menu bar UI (Obsidian + Crimson Red)

#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <winhttp.h>
#include <objidl.h>
#include <gdiplus.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace Gdiplus;

namespace {

constexpr UINT WM_TRAYICON = WM_APP + 1;
constexpr UINT WM_REFRESH_UI = WM_APP + 2;
constexpr UINT ID_TRAY_ICON = 1001;

constexpr UINT CMD_OPEN_PANEL = 2001;
constexpr UINT CMD_TOGGLE_SERVER = 2002;
constexpr UINT CMD_OPEN_DASHBOARD = 2003;
constexpr UINT CMD_COPY_API = 2004;
constexpr UINT CMD_OPEN_LOGS = 2005;
constexpr UINT CMD_QUIT_ONLY = 2006;
constexpr UINT CMD_STOP_AND_QUIT = 2007;

constexpr int kWinW = 392;
constexpr int kWinH = 618;

// Obsidian + Crimson Red palette (exact match to Lenano macOS MenuView.swift)
Color cInk(255, 21, 14, 16);
Color cSlate(255, 34, 22, 25);
Color cText(255, 245, 237, 240);
Color cMuted(255, 184, 161, 166);
Color cCrimson(255, 240, 69, 69);
Color cRuby(255, 250, 112, 112);
Color cAmber(255, 255, 189, 92);
Color cDanger(255, 255, 56, 92);
Color cRule(28, 255, 255, 255);
Color cBadgeBg(44, 240, 69, 69);
Color cBadgeBorder(115, 240, 69, 69);

enum class Phase { Checking, Stopped, Starting, Ready, Unavailable };

struct HitAction {
    RectF rect;
    std::string id;
    bool enabled = true;
};

struct AppState {
    std::mutex mu;
    Phase phase = Phase::Checking;
    std::string operation; // "", "Starting...", "Stopping...", "Restarting..."
    std::string error_msg;

    int selected_ctx = 65536;
    std::string selected_gov = "auto";
    int confirm_ctx = 0; // non-zero when awaiting user confirmation to switch context while online

    int live_ctx_limit = 65536;
    int live_ctx_used = 0;
    bool prefill_active = false;
    bool decode_active = false;
    bool is_busy = false;
    int prefill_loaded = 0;
    int prefill_total = 0;
    double prefill_progress = 0.0;
    double prefill_tps = 0.0;
    double decode_tps = 0.0;

    std::string live_gov = "auto";
    std::string gpu_name = "NVIDIA CUDA GPU";
    double gpu_util = -1.0;
    double gpu_temp = -1.0;
    double gpu_nvdec = -1.0;

    uint64_t vram_used = 0;
    uint64_t vram_budget = 0;
    uint64_t vram_total = 0;
    uint64_t ram_used = 0;
    uint64_t ram_total = 0;
    uint64_t swap_used = 0;
    int64_t swap_delta = 0;
    std::string pressure = "normal";

    double moe_hit_rate = -1.0;
    double nvme_live_gbs = -1.0;

    bool copied_flash = false;
    DWORD server_pid = 0;
    HANDLE server_handle = nullptr;
    std::string tailscale_url;
};

AppState g;
HWND g_hwnd = nullptr;
NOTIFYICONDATAW g_nid{};
HICON g_icon_ready = nullptr, g_icon_busy = nullptr, g_icon_stopped = nullptr;
std::vector<HitAction> g_hits;
std::string g_hover_id;
std::atomic<bool> g_running{true};
std::thread g_poll_thread;
fs::path g_root;
fs::path g_server_exe;
fs::path g_log_file;
fs::path g_pid_file;
float g_dpi_scale = 1.0f;

std::wstring widen(const std::string & s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring & w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

void save_prefs(int ctx, const std::string & gov) {
    HKEY hk = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\LenanoCUDA", 0, nullptr, 0, KEY_WRITE, nullptr, &hk, nullptr) == ERROR_SUCCESS) {
        DWORD dctx = DWORD(ctx);
        RegSetValueExW(hk, L"Context", 0, REG_DWORD, reinterpret_cast<const BYTE *>(&dctx), sizeof(dctx));
        std::wstring wgov = widen(gov);
        RegSetValueExW(hk, L"Governor", 0, REG_SZ, reinterpret_cast<const BYTE *>(wgov.c_str()), DWORD((wgov.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(hk);
    }
}

void load_prefs() {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\LenanoCUDA", 0, KEY_READ, &hk) == ERROR_SUCCESS) {
        DWORD dctx = 0, sz = sizeof(dctx), type = 0;
        if (RegQueryValueExW(hk, L"Context", nullptr, &type, reinterpret_cast<BYTE *>(&dctx), &sz) == ERROR_SUCCESS) {
            if (dctx == 65536 || dctx == 131072 || dctx == 262144) g.selected_ctx = int(dctx);
        }
        wchar_t buf[64]{};
        sz = sizeof(buf);
        if (RegQueryValueExW(hk, L"Governor", nullptr, &type, reinterpret_cast<BYTE *>(buf), &sz) == ERROR_SUCCESS) {
            std::string s = narrow(buf);
            if (s == "auto" || s == "strict" || s == "off") g.selected_gov = s;
        }
        RegCloseKey(hk);
    }
}

void resolve_paths() {
    wchar_t exe_buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
    fs::path exe_dir = fs::path(exe_buf).parent_path();

    // Find repo root containing web\dashboard.html
    std::vector<fs::path> roots = {
        exe_dir,
        exe_dir.parent_path(),
        exe_dir.parent_path().parent_path(),
        exe_dir.parent_path().parent_path().parent_path(),
        fs::path(widen(LENANO_HOME))
    };
    for (const auto & r : roots) {
        if (fs::exists(r / "web" / "dashboard.html")) {
            g_root = r;
            break;
        }
    }
    if (g_root.empty()) g_root = exe_dir.parent_path();

    // Locate lenano-cuda-server.exe
    std::vector<fs::path> bins = {
        exe_dir / "lenano-cuda-server.exe",
        g_root / "build" / "bin" / "lenano-cuda-server.exe",
        g_root / "build" / "bin" / "Release" / "lenano-cuda-server.exe"
    };
    for (const auto & b : bins) {
        if (fs::exists(b)) {
            g_server_exe = b;
            break;
        }
    }
    g_log_file = g_root / "logs" / "lenano-cuda-server.log";
    g_pid_file = g_root / "logs" / "lenano-cuda-server.pid";
}

// WinHTTP helper (timeout 700ms so tray never stalls)
std::optional<std::pair<int, std::string>> http_req(const std::wstring & method, const std::wstring & path, const std::string & body = "") {
    HINTERNET hSession = WinHttpOpen(L"LenanoTray/0.2", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
    if (!hSession) return std::nullopt;
    WinHttpSetTimeouts(hSession, 500, 500, 700, 700);
    HINTERNET hConn = WinHttpConnect(hSession, L"127.0.0.1", 8080, 0);
    if (!hConn) { WinHttpCloseHandle(hSession); return std::nullopt; }
    HINTERNET hReq = WinHttpOpenRequest(hConn, method.c_str(), path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (!hReq) { WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession); return std::nullopt; }

    LPCWSTR hdrs = body.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : L"Content-Type: application/json\r\n";
    BOOL ok = WinHttpSendRequest(hReq, hdrs, body.empty() ? 0 : -1L,
                                 body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char *>(body.data()),
                                 DWORD(body.size()), DWORD(body.size()), 0);
    std::optional<std::pair<int, std::string>> res;
    if (ok && WinHttpReceiveResponse(hReq, nullptr)) {
        DWORD status = 0, sz = sizeof(status);
        WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
        std::string data;
        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
            std::string chunk(avail, '\0');
            DWORD got = 0;
            if (!WinHttpReadData(hReq, chunk.data(), avail, &got) || got == 0) break;
            chunk.resize(got);
            data += chunk;
        }
        res = {int(status), std::move(data)};
    }
    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);
    return res;
}

DWORD find_running_server_pid() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    DWORD found = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"lenano-cuda-server.exe") == 0) {
                found = pe.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

void poll_server_once() {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatusEx(&ms);

    auto hresp = http_req(L"GET", L"/health");
    auto tresp = http_req(L"GET", L"/telemetry");
    DWORD pid = find_running_server_pid();

    std::lock_guard lk(g.mu);
    g.server_pid = pid;
    g.ram_total = ms.ullTotalPhys;
    g.ram_used = ms.ullTotalPhys > ms.ullAvailPhys ? (ms.ullTotalPhys - ms.ullAvailPhys) : 0;

    bool is_lenano = false;
    bool is_ready = false;
    if (hresp && !hresp->second.empty()) {
        auto hj = Json::parse(hresp->second, nullptr, false);
        if (hj.is_object() && hj.contains("model") && hj.contains("engine_state")) {
            is_lenano = true;
            is_ready = hj.value("status", "") == "ready" && hj["model"].value("loaded", false);
            if (hj["model"].contains("context_limit") && hj["model"]["context_limit"].is_number_integer()) {
                g.live_ctx_limit = hj["model"]["context_limit"].get<int>();
            }
            if (hj.contains("gpu") && hj["gpu"].is_object()) {
                auto & gj = hj["gpu"];
                if (gj.contains("model") && gj["model"].is_string()) g.gpu_name = gj["model"].get<std::string>();
                if (gj.contains("device_util_pct") && gj["device_util_pct"].is_number()) g.gpu_util = gj["device_util_pct"].get<double>();
                if (gj.contains("temp_c") && gj["temp_c"].is_number()) g.gpu_temp = gj["temp_c"].get<double>();
                if (gj.contains("nvdec_util_pct") && gj["nvdec_util_pct"].is_number()) g.gpu_nvdec = gj["nvdec_util_pct"].get<double>();
                if (gj.contains("governor_mode") && gj["governor_mode"].is_string()) g.live_gov = gj["governor_mode"].get<std::string>();
            }
            if (hj.contains("memory") && hj["memory"].is_object()) {
                auto & mj = hj["memory"];
                g.vram_used = mj.value("vram_used_bytes", uint64_t(0));
                g.vram_total = mj.value("vram_total_bytes", uint64_t(0));
                g.vram_budget = mj.value("vram_budget_bytes", g.vram_total);
                g.swap_delta = mj.value("swap_delta_bytes", int64_t(0));
                if (mj.contains("memory_pressure") && mj["memory_pressure"].is_string()) g.pressure = mj["memory_pressure"].get<std::string>();
            }
        }
    }

    if (tresp && tresp->first == 200 && !tresp->second.empty()) {
        auto tj = Json::parse(tresp->second, nullptr, false);
        if (tj.is_object()) {
            is_lenano = true;
            std::string st = tj.contains("instance") ? tj["instance"].value("state", "") : "";
            g.prefill_active = (st == "prefill") || (tj.contains("prefill") && tj["prefill"].value("active", false));
            g.decode_active = (st == "decode");
            g.is_busy = g.prefill_active || g.decode_active || (tj.contains("work") && tj["work"].value("active_requests", 0) > 0);
            if (tj.contains("kv_cache") && tj["kv_cache"].is_object()) {
                g.live_ctx_limit = tj["kv_cache"].value("capacity_tokens", g.live_ctx_limit);
                g.live_ctx_used = tj["kv_cache"].value("used_tokens", 0);
            }
            if (tj.contains("prefill") && tj["prefill"].is_object()) {
                g.prefill_loaded = tj["prefill"].value("loaded_tokens", 0);
                g.prefill_total = tj["prefill"].value("total_tokens", 0);
                g.prefill_progress = tj["prefill"].value("progress", 0.0);
            }
            if (tj.contains("rates") && tj["rates"].is_object()) {
                auto & rj = tj["rates"];
                if (rj.contains("prefill_tok_s") && rj["prefill_tok_s"].is_number()) g.prefill_tps = rj["prefill_tok_s"].get<double>();
                if (rj.contains("decode_tok_s") && rj["decode_tok_s"].is_number()) g.decode_tps = rj["decode_tok_s"].get<double>();
            }
            if (tj.contains("moe_cache") && tj["moe_cache"].is_object()) {
                auto & mc = tj["moe_cache"];
                if (mc.contains("hit_rate_window") && mc["hit_rate_window"].is_number()) g.moe_hit_rate = mc["hit_rate_window"].get<double>();
                else if (mc.contains("hit_rate_lifetime") && mc["hit_rate_lifetime"].is_number()) g.moe_hit_rate = mc["hit_rate_lifetime"].get<double>();
            }
            if (tj.contains("nvme_stream") && tj["nvme_stream"].is_object()) {
                auto & ns = tj["nvme_stream"];
                if (ns.contains("live_gbs") && ns["live_gbs"].is_number()) g.nvme_live_gbs = ns["live_gbs"].get<double>();
            }
            if (tj.contains("memory_budget") && tj["memory_budget"].is_object()) {
                auto & mb = tj["memory_budget"];
                g.swap_used = mb.value("swap_used_bytes", uint64_t(0));
                g.swap_delta = mb.value("swap_delta_bytes", g.swap_delta);
                g.vram_used = mb.value("vram_used_bytes", g.vram_used);
                g.vram_budget = mb.value("vram_budget_bytes", g.vram_budget);
                g.vram_total = mb.value("vram_total_bytes", g.vram_total);
                if (mb.contains("memory_pressure") && mb["memory_pressure"].is_string()) g.pressure = mb["memory_pressure"].get<std::string>();
            }
            if (tj.contains("gpu_governor") && tj["gpu_governor"].is_object()) {
                auto & gg = tj["gpu_governor"];
                if (gg.contains("device_util_pct") && gg["device_util_pct"].is_number()) g.gpu_util = gg["device_util_pct"].get<double>();
                if (gg.contains("temp_c") && gg["temp_c"].is_number()) g.gpu_temp = gg["temp_c"].get<double>();
                if (gg.contains("nvdec_util_pct") && gg["nvdec_util_pct"].is_number()) g.gpu_nvdec = gg["nvdec_util_pct"].get<double>();
                if (gg.contains("governor_mode") && gg["governor_mode"].is_string()) g.live_gov = gg["governor_mode"].get<std::string>();
            }
        }
    }

    if (is_ready) {
        g.phase = Phase::Ready;
        if (g.live_ctx_limit == 65536 || g.live_ctx_limit == 131072 || g.live_ctx_limit == 262144) g.selected_ctx = g.live_ctx_limit;
        if (g.live_gov == "auto" || g.live_gov == "strict" || g.live_gov == "off") g.selected_gov = g.live_gov;
    } else if (is_lenano || pid != 0) {
        g.phase = Phase::Starting;
    } else if (hresp.has_value()) {
        g.phase = Phase::Unavailable;
    } else {
        g.phase = Phase::Stopped;
        g.prefill_active = false;
        g.decode_active = false;
        g.is_busy = false;
        g.vram_used = 0;
        g.gpu_util = -1.0;
        g.gpu_temp = -1.0;
        g.gpu_nvdec = -1.0;
    }
}

void stop_server_sync() {
    DWORD pid = find_running_server_pid();
    if (pid == 0) {
        std::lock_guard lk(g.mu);
        if (g.server_handle) { CloseHandle(g.server_handle); g.server_handle = nullptr; }
        return;
    }
    HANDLE hp = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
    if (hp) {
        TerminateProcess(hp, 0);
        WaitForSingleObject(hp, 5000);
        CloseHandle(hp);
    }
    std::lock_guard lk(g.mu);
    if (g.server_handle) { CloseHandle(g.server_handle); g.server_handle = nullptr; }
    g.server_pid = 0;
}

void sync_vibe_config(int ctx) {
    wchar_t * prof = _wgetenv(L"USERPROFILE");
    if (!prof || !*prof) return;
    fs::path vibe_cfg = fs::path(prof) / L".vibe" / L"config.toml";
    if (!fs::exists(vibe_cfg)) return;
    int threshold = (ctx >= 262144) ? 200000 : ((ctx >= 131072) ? 104000 : 52000);
    std::ifstream in(vibe_cfg, std::ios::binary);
    if (!in) return;
    std::string line, out;
    bool changed = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string trimmed = line;
        trimmed.erase(0, trimmed.find_first_not_of(" \t"));
        if (trimmed.rfind("auto_compact_threshold", 0) == 0) {
            out += "auto_compact_threshold = " + std::to_string(threshold) + "\n";
            changed = true;
        } else {
            out += line + "\n";
        }
    }
    in.close();
    if (changed) {
        std::ofstream fout(vibe_cfg, std::ios::binary | std::ios::trunc);
        fout << out;
    }
}

void start_server_sync(int ctx, const std::string & gov) {
    if (g_server_exe.empty() || !fs::exists(g_server_exe)) {
        std::lock_guard lk(g.mu);
        g.error_msg = "lenano-cuda-server.exe not found. Run build-windows.ps1 first.";
        return;
    }
    std::error_code ec;
    fs::create_directories(g_log_file.parent_path(), ec);

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE hLog = CreateFileW(g_log_file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

    std::wostringstream cmd;
    cmd << L"\"" << g_server_exe.wstring() << L"\" --host 127.0.0.1 --port 8080"
        << L" -c " << ctx
        << L" --gpu-governor " << widen(gov);
    std::wstring cmdStr = cmd.str();

    SetEnvironmentVariableW(L"LENANO_HOME", g_root.c_str());

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hLog ? hLog : GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = hLog ? hLog : GetStdHandle(STD_ERROR_HANDLE);
    si.hStdInput = nullptr;

    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(g_server_exe.c_str(), cmdStr.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP, nullptr, g_root.c_str(), &si, &pi);
    if (hLog) CloseHandle(hLog);
    if (!ok) {
        std::lock_guard lk(g.mu);
        g.error_msg = "Failed to launch lenano-cuda-server.exe (Win32 error " + std::to_string(GetLastError()) + ")";
        return;
    }
    CloseHandle(pi.hThread);
    {
        std::ofstream pf(g_pid_file);
        pf << pi.dwProcessId << "\n";
    }
    {
        std::lock_guard lk(g.mu);
        if (g.server_handle) CloseHandle(g.server_handle);
        g.server_handle = pi.hProcess;
        g.server_pid = pi.dwProcessId;
    }

    // Wait up to 90s for /health ready
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);
    while (std::chrono::steady_clock::now() < deadline && g_running.load()) {
        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) {
            DWORD code = 0;
            GetExitCodeProcess(pi.hProcess, &code);
            std::lock_guard lk(g.mu);
            g.error_msg = "Server exited during load (code " + std::to_string(code) + "). Open Logs for details.";
            return;
        }
        poll_server_once();
        if (g_hwnd) PostMessageW(g_hwnd, WM_REFRESH_UI, 0, 0);
        {
            std::lock_guard lk(g.mu);
            if (g.phase == Phase::Ready) {
                sync_vibe_config(ctx);
                return;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(350));
    }
    std::lock_guard lk(g.mu);
    g.error_msg = "Server did not become ready within 90s. Open Logs for details.";
}

void run_async_op(const std::string & label, std::function<void()> fn) {
    {
        std::lock_guard lk(g.mu);
        if (!g.operation.empty()) return;
        g.operation = label;
        g.error_msg.clear();
        g.confirm_ctx = 0;
    }
    if (g_hwnd) PostMessageW(g_hwnd, WM_REFRESH_UI, 0, 0);
    std::thread([fn = std::move(fn)] {
        fn();
        poll_server_once();
        {
            std::lock_guard lk(g.mu);
            g.operation.clear();
        }
        if (g_hwnd) PostMessageW(g_hwnd, WM_REFRESH_UI, 0, 0);
    }).detach();
}

// Create crisp GDI+ system tray icon with status dot
HICON make_tray_icon(Color dotColor) {
    Bitmap bmp(32, 32, PixelFormat32bppARGB);
    Graphics gr(&bmp);
    gr.SetSmoothingMode(SmoothingModeAntiAlias);
    gr.Clear(Color(0, 0, 0, 0));

    GraphicsPath bg;
    int r = 7;
    bg.AddArc(1, 1, r * 2, r * 2, 180, 90);
    bg.AddArc(31 - r * 2, 1, r * 2, r * 2, 270, 90);
    bg.AddArc(31 - r * 2, 31 - r * 2, r * 2, r * 2, 0, 90);
    bg.AddArc(1, 31 - r * 2, r * 2, r * 2, 90, 90);
    bg.CloseFigure();

    SolidBrush bBg(Color(255, 24, 10, 12));
    Pen pBorder(Color(200, 239, 68, 68), 1.5f);
    gr.FillPath(&bBg, &bg);
    gr.DrawPath(&pBorder, &bg);

    // Bold Crimson "L"
    SolidBrush bL(Color(255, 239, 68, 68));
    gr.FillRectangle(&bL, 7, 6, 5, 19);
    gr.FillRectangle(&bL, 7, 20, 17, 5);

    // Status indicator dot (top right)
    SolidBrush bDot(dotColor);
    gr.FillEllipse(&bDot, 17, 6, 9, 9);

    HICON icon = nullptr;
    bmp.GetHICON(&icon);
    return icon;
}

void update_tray_icon() {
    Phase p;
    bool busy;
    std::string op;
    {
        std::lock_guard lk(g.mu);
        p = g.phase;
        busy = g.is_busy;
        op = g.operation;
    }
    HICON next = g_icon_stopped;
    if (!op.empty() || p == Phase::Starting || p == Phase::Unavailable || busy) next = g_icon_busy;
    else if (p == Phase::Ready) next = g_icon_ready;

    if (g_nid.hIcon != next) {
        g_nid.hIcon = next;
        Shell_NotifyIconW(NIM_MODIFY, &g_nid);
    }
}

void add_round_rect(GraphicsPath & path, const RectF & r, float rad) {
    float d = rad * 2.0f;
    path.AddArc(r.X, r.Y, d, d, 180, 90);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    path.CloseFigure();
}

void fill_round(Graphics & gr, const RectF & r, float rad, Color fill, Color border = Color(0, 0, 0, 0)) {
    GraphicsPath p;
    add_round_rect(p, r, rad);
    SolidBrush br(fill);
    gr.FillPath(&br, &p);
    if (border.GetAlpha() > 0) {
        Pen pen(border, 1.0f);
        gr.DrawPath(&pen, &p);
    }
}

void draw_bar(Graphics & gr, float x, float y, float w, float h, double frac, Color tint) {
    fill_round(gr, RectF(x, y, w, h), h * 0.5f, cRule);
    double f = std::clamp(frac, 0.0, 1.0);
    if (f > 0.005) {
        float fw = std::max(h, float(w * f));
        fill_round(gr, RectF(x, y, fw, h), h * 0.5f, tint);
    }
}

std::wstring fmt_int(int v) {
    std::string s = std::to_string(v);
    int n = int(s.size()) - 3;
    while (n > 0) { s.insert(n, ","); n -= 3; }
    return widen(s);
}

std::wstring fmt_dec(double v, int prec = 1) {
    std::wostringstream os;
    os << std::fixed << std::setprecision(prec) << v;
    return os.str();
}

std::wstring fmt_gib(uint64_t b) { return fmt_dec(double(b) / 1073741824.0, 1); }

void paint_panel(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    int W = rc.right - rc.left;
    int H = rc.bottom - rc.top;

    Bitmap back(W, H, PixelFormat32bppARGB);
    Graphics gr(&back);
    gr.SetSmoothingMode(SmoothingModeAntiAlias);
    gr.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    gr.ScaleTransform(g_dpi_scale, g_dpi_scale);

    // Snapshot state under lock
    AppState st;
    {
        std::lock_guard lk(g.mu);
        st.phase = g.phase;
        st.operation = g.operation;
        st.error_msg = g.error_msg;
        st.selected_ctx = g.selected_ctx;
        st.selected_gov = g.selected_gov;
        st.confirm_ctx = g.confirm_ctx;
        st.live_ctx_limit = g.live_ctx_limit;
        st.live_ctx_used = g.live_ctx_used;
        st.prefill_active = g.prefill_active;
        st.decode_active = g.decode_active;
        st.is_busy = g.is_busy;
        st.prefill_loaded = g.prefill_loaded;
        st.prefill_total = g.prefill_total;
        st.prefill_progress = g.prefill_progress;
        st.prefill_tps = g.prefill_tps;
        st.decode_tps = g.decode_tps;
        st.live_gov = g.live_gov;
        st.gpu_name = g.gpu_name;
        st.gpu_util = g.gpu_util;
        st.gpu_temp = g.gpu_temp;
        st.gpu_nvdec = g.gpu_nvdec;
        st.vram_used = g.vram_used;
        st.vram_budget = g.vram_budget;
        st.vram_total = g.vram_total;
        st.ram_used = g.ram_used;
        st.ram_total = g.ram_total;
        st.swap_used = g.swap_used;
        st.swap_delta = g.swap_delta;
        st.pressure = g.pressure;
        st.moe_hit_rate = g.moe_hit_rate;
        st.nvme_live_gbs = g.nvme_live_gbs;
        st.copied_flash = g.copied_flash;
    }

    g_hits.clear();

    // Fonts
    Font fTitle(L"Segoe UI", 14.5f, FontStyleBold, UnitPoint);
    Font fSec(L"Segoe UI", 9.0f, FontStyleBold, UnitPoint);
    Font fBody(L"Segoe UI", 8.5f, FontStyleRegular, UnitPoint);
    Font fSmall(L"Segoe UI", 7.8f, FontStyleRegular, UnitPoint);
    Font fSmallBold(L"Segoe UI", 7.8f, FontStyleBold, UnitPoint);
    Font fBigMono(L"Cascadia Mono", 16.0f, FontStyleBold, UnitPoint);
    Font fMedMono(L"Cascadia Mono", 13.0f, FontStyleBold, UnitPoint);
    Font fMono(L"Cascadia Mono", 8.2f, FontStyleRegular, UnitPoint);
    Font fMonoBold(L"Cascadia Mono", 8.5f, FontStyleBold, UnitPoint);

    SolidBrush bText(cText), bMuted(cMuted), bRuby(cRuby), bAmber(cAmber), bWhite(Color(255, 255, 255, 255));
    StringFormat sfLeft; sfLeft.SetAlignment(StringAlignmentNear); sfLeft.SetLineAlignment(StringAlignmentCenter);
    StringFormat sfRight; sfRight.SetAlignment(StringAlignmentFar); sfRight.SetLineAlignment(StringAlignmentCenter);
    StringFormat sfCenter; sfCenter.SetAlignment(StringAlignmentCenter); sfCenter.SetLineAlignment(StringAlignmentCenter);

    // Background + outer border
    gr.Clear(cInk);
    {
        Pen pOut(Color(50, 255, 255, 255), 1.0f);
        gr.DrawRectangle(&pOut, 0.5f, 0.5f, float(kWinW) - 1.0f, float(kWinH) - 1.0f);
    }

    const float pad = 16.0f;
    const float innerW = float(kWinW) - 2 * pad;
    float y = 14.0f;

    const bool online = (st.phase == Phase::Ready);
    const bool stopped = (st.phase == Phase::Stopped);
    const bool busyOp = !st.operation.empty();
    Color statusCol = (busyOp || st.phase == Phase::Starting || st.phase == Phase::Unavailable) ? cAmber : (online ? cRuby : cMuted);

    // 1. HEADER
    fill_round(gr, RectF(pad, y, 36, 36), 9, cBadgeBg, cBadgeBorder);
    {
        SolidBrush bCr(cCrimson);
        gr.FillRectangle(&bCr, pad + 10, y + 8, 5.0f, 19.0f);
        gr.FillRectangle(&bCr, pad + 10, y + 22, 16.0f, 5.0f);
        SolidBrush bRb(cRuby);
        gr.FillEllipse(&bRb, pad + 20, y + 8, 7.0f, 7.0f);
    }
    gr.DrawString(L"Lenano", -1, &fTitle, PointF(pad + 44, y - 1), &bText);
    fill_round(gr, RectF(pad + 124, y + 4, 86, 17), 8.5f, cBadgeBg);
    gr.DrawString(L"CUDA · 95B", -1, &fSmallBold, RectF(pad + 124, y + 4, 86, 17), &sfCenter, &bRuby);

    std::wstring stTitle;
    if (busyOp) stTitle = widen(st.operation);
    else if (st.phase == Phase::Checking) stTitle = L"Checking server…";
    else if (stopped) stTitle = L"Server stopped";
    else if (st.phase == Phase::Starting) stTitle = L"Loading Mistral 5 Nano…";
    else if (st.phase == Phase::Unavailable) stTitle = L"Port 8080 in use";
    else if (st.prefill_active) stTitle = L"Prefilling · " + std::to_wstring(int(std::round(st.prefill_progress * 100))) + L"%";
    else if (st.decode_active) stTitle = L"Decoding";
    else stTitle = L"Server online";

    {
        SolidBrush bSt(statusCol);
        gr.FillEllipse(&bSt, pad + 46, y + 26, 6.0f, 6.0f);
        gr.DrawString(stTitle.c_str(), -1, &fSmallBold, PointF(pad + 56, y + 22), &bSt);
    }

    RectF rToggle(pad + innerW - 76, y + 4, 76, 28);
    bool hoverToggle = (g_hover_id == "toggle");
    Color togBg = stopped ? (hoverToggle ? cRuby : cCrimson) : (hoverToggle ? Color(255, 52, 34, 38) : cSlate);
    fill_round(gr, rToggle, 6, togBg, Color(40, 255, 255, 255));
    gr.DrawString(stopped ? L"Start" : L"Stop", -1, &fSmallBold, rToggle, &sfCenter, &bWhite);
    g_hits.push_back({rToggle, "toggle", !busyOp && st.phase != Phase::Unavailable});

    y += 48.0f;

    // 2. CONTEXT CARD
    const float ctxH = st.confirm_ctx ? 168.0f : 122.0f;
    fill_round(gr, RectF(pad, y, innerW, ctxH), 10, cSlate, cRule);
    {
        float cx = pad + 11, cy = y + 9, cw = innerW - 22;
        int lim = online ? st.live_ctx_limit : st.selected_ctx;
        double frac = (online && lim > 0) ? double(st.live_ctx_used) / double(lim) : 0.0;
        gr.DrawString(L"Context Used", -1, &fSec, PointF(cx, cy), &bText);
        std::wstring pct = online ? (fmt_dec(frac * 100.0, 1) + L"%") : L"—";
        fill_round(gr, RectF(cx + cw - 48, cy, 48, 17), 8.5f, cBadgeBg);
        gr.DrawString(pct.c_str(), -1, &fMonoBold, RectF(cx + cw - 48, cy, 48, 17), &sfCenter, &bRuby);

        std::wstring usedStr = online ? fmt_int(st.live_ctx_used) : L"—";
        std::wstring limStr = L"/ " + fmt_int(lim) + L" tokens";
        gr.DrawString(usedStr.c_str(), -1, &fBigMono, PointF(cx, cy + 20), &bRuby);
        gr.DrawString(limStr.c_str(), -1, &fMono, PointF(cx + 125, cy + 29), &bMuted);

        draw_bar(gr, cx, cy + 52, cw, 5.5f, frac, cCrimson);

        // 64K / 128K / 256K segmented control
        RectF segBg(cx, cy + 66, cw, 32);
        fill_round(gr, segBg, 8, cInk);
        const int presets[3] = {65536, 131072, 262144};
        const wchar_t * labels[3] = {L"64K", L"128K", L"256K"};
        float bw = (cw - 12) / 3.0f;
        int activePreset = online ? st.live_ctx_limit : st.selected_ctx;
        for (int i = 0; i < 3; i++) {
            RectF rb(cx + 3 + i * (bw + 3), cy + 69, bw, 26);
            bool sel = (activePreset == presets[i]);
            std::string cid = "ctx_" + std::to_string(presets[i]);
            if (sel) fill_round(gr, rb, 5, cCrimson);
            else if (g_hover_id == cid) fill_round(gr, rb, 5, Color(35, 255, 255, 255));
            gr.DrawString(labels[i], -1, &fMonoBold, rb, &sfCenter, sel ? &bWhite : &bMuted);
            g_hits.push_back({rb, cid, !busyOp});
        }

        if (st.confirm_ctx) {
            std::wstring warn = L"Switching context restarts Lenano CUDA and clears KV cache.";
            gr.DrawString(warn.c_str(), -1, &fSmall, PointF(cx, cy + 104), &bAmber);
            RectF rCancel(cx + cw - 178, cy + 125, 68, 25);
            RectF rSwitch(cx + cw - 104, cy + 125, 104, 25);
            fill_round(gr, rCancel, 6, cInk, cRule);
            gr.DrawString(L"Cancel", -1, &fSmallBold, rCancel, &sfCenter, &bText);
            fill_round(gr, rSwitch, 6, cCrimson);
            std::wstring sw = L"Switch " + std::to_wstring(st.confirm_ctx / 1024) + L"K";
            gr.DrawString(sw.c_str(), -1, &fSmallBold, rSwitch, &sfCenter, &bWhite);
            g_hits.push_back({rCancel, "ctx_cancel", true});
            g_hits.push_back({rSwitch, "ctx_confirm", true});
        }
    }
    y += ctxH + 10.0f;

    // 3. RATES CARD (Prefill / Decode + progress)
    fill_round(gr, RectF(pad, y, innerW, 88), 10, cSlate, cRule);
    {
        float cx = pad + 11, cy = y + 9, cw = innerW - 22;
        float halfW = (cw - 14) * 0.5f;

        // Prefill
        gr.DrawString(L"Prefill", -1, &fSec, PointF(cx, cy), &bText);
        if (st.prefill_tps > 0) {
            gr.DrawString(st.prefill_active ? L"Live" : L"Last", -1, &fSmall, RectF(cx, cy, halfW, 14), &sfRight, st.prefill_active ? &bRuby : &bMuted);
        }
        std::wstring pfStr = st.prefill_tps > 0 ? fmt_dec(st.prefill_tps, 1) : L"—";
        gr.DrawString(pfStr.c_str(), -1, &fMedMono, PointF(cx, cy + 18), &bText);
        gr.DrawString(L"tok/s", -1, &fSmall, PointF(cx + 82, cy + 25), &bMuted);

        // Vertical rule
        SolidBrush bRule(cRule);
        gr.FillRectangle(&bRule, cx + halfW + 7, cy + 4, 1.0f, 36.0f);

        // Decode
        float dx = cx + halfW + 14;
        gr.DrawString(L"Decode", -1, &fSec, PointF(dx, cy), &bText);
        if (st.decode_tps > 0) {
            gr.DrawString(st.decode_active ? L"Live" : L"Last", -1, &fSmall, RectF(dx, cy, halfW, 14), &sfRight, st.decode_active ? &bRuby : &bMuted);
        }
        std::wstring dgStr = st.decode_tps > 0 ? fmt_dec(st.decode_tps, 1) : L"—";
        gr.DrawString(dgStr.c_str(), -1, &fMedMono, PointF(dx, cy + 18), &bText);
        gr.DrawString(L"tok/s", -1, &fSmall, PointF(dx + 82, cy + 25), &bMuted);

        std::wstring plLabel = st.prefill_active ? L"Loading context…" : (st.prefill_total > 0 ? L"Last context load" : L"Prefill load");
        std::wstring plRight = st.prefill_total > 0 ? (fmt_int(st.prefill_loaded) + L" / " + fmt_int(st.prefill_total)) : L"Idle";
        gr.DrawString(plLabel.c_str(), -1, &fSmall, PointF(cx, cy + 50), &bMuted);
        gr.DrawString(plRight.c_str(), -1, &fMono, RectF(cx, cy + 50, cw, 14), &sfRight, st.prefill_active ? &bRuby : &bMuted);
        draw_bar(gr, cx, cy + 68, cw, 5.0f, st.prefill_progress, st.prefill_active ? cRuby : Color(165, 240, 69, 69));
    }
    y += 98.0f;

    // 4. GPU GOVERNOR CARD (CUDA NVML: GPU % · Temp · NVDEC)
    fill_round(gr, RectF(pad, y, innerW, 66), 10, cSlate, cRule);
    {
        float cx = pad + 11, cy = y + 8, cw = innerW - 22;
        gr.DrawString(L"GPU Governor", -1, &fSec, PointF(cx, cy), &bText);
        std::wostringstream gstat;
        gstat << L"GPU " << (st.gpu_util >= 0 ? std::to_wstring(int(std::round(st.gpu_util))) + L"%" : L"—")
              << L" · " << (st.gpu_temp >= 0 ? std::to_wstring(int(std::round(st.gpu_temp))) + L"°C" : L"—")
              << L" · NVDEC " << (st.gpu_nvdec >= 0 ? std::to_wstring(int(std::round(st.gpu_nvdec))) + L"%" : L"—");
        gr.DrawString(gstat.str().c_str(), -1, &fMono, RectF(cx, cy, cw, 14), &sfRight, &bMuted);

        fill_round(gr, RectF(cx, cy + 23, cw, 28), 7, cInk);
        const char * gmodes[3] = {"auto", "strict", "off"};
        const wchar_t * glabels[3] = {L"Auto", L"Strict", L"Off"};
        std::string curGov = online ? st.live_gov : st.selected_gov;
        float bw = (cw - 8) / 3.0f;
        for (int i = 0; i < 3; i++) {
            RectF rb(cx + 2 + i * (bw + 2), cy + 25, bw, 24);
            bool active = (curGov == gmodes[i]);
            std::string gid = std::string("gov_") + gmodes[i];
            if (active) fill_round(gr, rb, 5, i == 2 ? Color(220, 255, 189, 92) : cCrimson);
            else if (g_hover_id == gid) fill_round(gr, rb, 5, Color(35, 255, 255, 255));
            gr.DrawString(glabels[i], -1, &fSmallBold, rb, &sfCenter, active ? &bWhite : &bMuted);
            g_hits.push_back({rb, gid, !busyOp});
        }
    }
    y += 76.0f;

    // 5. MEMORY & CACHE TELEMETRY
    {
        float cx = pad + 2, cw = innerW - 4;
        auto draw_row = [&](const wchar_t * label, const std::wstring & val, Color tint) {
            gr.DrawString(label, -1, &fBody, PointF(cx, y), &bMuted);
            SolidBrush bt(tint);
            gr.DrawString(val.c_str(), -1, &fMono, RectF(cx, y, cw, 15), &sfRight, &bt);
            y += 18.0f;
        };

        uint64_t vbud = st.vram_budget ? st.vram_budget : (12ull << 30);
        double vfrac = vbud > 0 ? double(st.vram_used) / double(vbud) : 0.0;
        Color vTint = !online ? cMuted : (vfrac > 0.96 ? cDanger : (vfrac > 0.88 ? cAmber : cRuby));
        std::wstring vStr = online ? (fmt_gib(st.vram_used) + L" / " + fmt_gib(vbud) + L" GiB") : L"—";
        draw_row(L"CUDA VRAM", vStr, vTint);
        draw_bar(gr, cx, y - 2, cw, 5.0f, vfrac, vTint);
        y += 8.0f;

        std::wstring ramStr = st.ram_total ? (fmt_gib(st.ram_used) + L" / " + fmt_gib(st.ram_total) + L" GiB") : L"—";
        draw_row(L"System RAM", ramStr, cText);

        Color pCol = (st.pressure == "critical") ? cDanger : (st.pressure == "warning" ? cAmber : cRuby);
        std::wstring pStr = st.pressure.empty() ? L"—" : widen(st.pressure);
        if (!pStr.empty()) pStr[0] = towupper(pStr[0]);
        draw_row(L"Memory pressure", pStr, online ? pCol : cMuted);

        std::wstring swStr = online ? (fmt_gib(st.swap_used) + L" GiB · " + (st.swap_delta < 0 ? L"-" : L"+") + fmt_gib(uint64_t(std::llabs(st.swap_delta)))) : L"—";
        draw_row(L"Pagefile · Δ since start", swStr, cText);

        std::wstring mcStr = (st.moe_hit_rate >= 0) ? (fmt_dec(st.moe_hit_rate * 100.0, 1) + L"%") : L"—";
        if (st.nvme_live_gbs >= 0 && online) mcStr += L" · " + fmt_dec(st.nvme_live_gbs, 1) + L" GB/s";
        draw_row(L"MoE VRAM Cache · I/O", mcStr, online ? cRuby : cMuted);
    }

    if (!st.error_msg.empty()) {
        std::wstring err = widen(st.error_msg);
        gr.DrawString(err.c_str(), -1, &fSmall, RectF(pad, y, innerW, 28), &sfLeft, &bAmber);
    }

    // 6. FOOTER
    float fy = float(kWinH) - 40.0f;
    {
        SolidBrush bRule(cRule);
        gr.FillRectangle(&bRule, pad, fy - 8, innerW, 1.0f);
    }
    struct FootBtn { const char * id; std::wstring label; float w; bool enabled; };
    std::vector<FootBtn> fbtns = {
        {"dashboard", L"Dashboard", 74, online},
        {"tailscale", L"Tailscale", 62, online},
        {"copy_api", st.copied_flash ? L"Copied" : L"API", 48, true},
        {"logs", L"Logs", 42, true},
        {"restart", L"Restart", 54, online && !busyOp},
        {"quit", L"Quit", 42, !busyOp}
    };
    float fx = pad;
    for (const auto & fb : fbtns) {
        RectF r(fx, fy, fb.w, 24);
        if (fb.enabled && g_hover_id == fb.id) fill_round(gr, r, 5, Color(30, 255, 255, 255));
        Color tc = !fb.enabled ? Color(90, 184, 161, 166) : (g_hover_id == fb.id ? cText : cMuted);
        SolidBrush bt(tc);
        gr.DrawString(fb.label.c_str(), -1, &fSmallBold, r, &sfCenter, &bt);
        g_hits.push_back({r, fb.id, fb.enabled});
        fx += fb.w + 6.0f;
    }

    Graphics screen(hdc);
    screen.DrawImage(&back, 0, 0);
    EndPaint(hwnd, &ps);
}

void show_panel_near_tray() {
    POINT pt{};
    GetCursorPos(&pt);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi);
    int w = int(std::round(kWinW * g_dpi_scale));
    int h = int(std::round(kWinH * g_dpi_scale));
    int x = std::clamp(int(pt.x) - w / 2, int(mi.rcWork.left) + 8, int(mi.rcWork.right) - w - 8);
    int y = int(mi.rcWork.bottom) - h - 8;
    SetWindowPos(g_hwnd, HWND_TOPMOST, x, y, w, h, SWP_SHOWWINDOW);
    SetForegroundWindow(g_hwnd);
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

void handle_click(const std::string & id) {
    if (id == "toggle") {
        Phase p; int ctx; std::string gov;
        { std::lock_guard lk(g.mu); p = g.phase; ctx = g.selected_ctx; gov = g.selected_gov; }
        if (p == Phase::Stopped) {
            run_async_op("Loading Mistral 5 Nano…", [ctx, gov] { start_server_sync(ctx, gov); });
        } else {
            run_async_op("Stopping Lenano CUDA…", [] { stop_server_sync(); });
        }
    } else if (id == "restart") {
        int ctx; std::string gov;
        { std::lock_guard lk(g.mu); ctx = g.live_ctx_limit; gov = g.live_gov; }
        run_async_op("Restarting Lenano CUDA…", [ctx, gov] { stop_server_sync(); start_server_sync(ctx, gov); });
    } else if (id.rfind("ctx_", 0) == 0) {
        if (id == "ctx_cancel") {
            std::lock_guard lk(g.mu);
            g.confirm_ctx = 0;
        } else if (id == "ctx_confirm") {
            int nextCtx = 65536; std::string gov;
            { std::lock_guard lk(g.mu); nextCtx = g.confirm_ctx; gov = g.live_gov; g.selected_ctx = nextCtx; g.confirm_ctx = 0; }
            save_prefs(nextCtx, gov);
            run_async_op("Reloading with new context…", [nextCtx, gov] { stop_server_sync(); start_server_sync(nextCtx, gov); });
        } else {
            int chosen = std::stoi(id.substr(4));
            std::lock_guard lk(g.mu);
            if (g.phase == Phase::Ready) {
                if (chosen != g.live_ctx_limit) g.confirm_ctx = chosen;
            } else {
                g.selected_ctx = chosen;
                save_prefs(g.selected_ctx, g.selected_gov);
            }
        }
    } else if (id.rfind("gov_", 0) == 0) {
        std::string mode = id.substr(4);
        bool online = false; int ctx = 65536;
        { std::lock_guard lk(g.mu); g.selected_gov = mode; online = (g.phase == Phase::Ready); ctx = g.selected_ctx; }
        save_prefs(ctx, mode);
        if (online) {
            std::thread([mode] {
                http_req(L"POST", L"/v1/governor", std::string("{\"mode\":\"") + mode + "\"}");
                poll_server_once();
                if (g_hwnd) PostMessageW(g_hwnd, WM_REFRESH_UI, 0, 0);
            }).detach();
        }
    } else if (id == "dashboard") {
        ShellExecuteW(nullptr, L"open", L"http://127.0.0.1:8080/monitor", nullptr, nullptr, SW_SHOWNORMAL);
    } else if (id == "tailscale") {
        std::wstring url = L"http://127.0.0.1:8080/monitor";
        {
            std::lock_guard lk(g.mu);
            if (!g.tailscale_url.empty()) url = widen(g.tailscale_url);
        }
        ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (id == "copy_api") {
        if (OpenClipboard(g_hwnd)) {
            EmptyClipboard();
            const wchar_t * txt = L"http://127.0.0.1:8080/v1";
            size_t bytes = (wcslen(txt) + 1) * sizeof(wchar_t);
            HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
            if (hMem) {
                memcpy(GlobalLock(hMem), txt, bytes);
                GlobalUnlock(hMem);
                SetClipboardData(CF_UNICODETEXT, hMem);
            }
            CloseClipboard();
        }
        { std::lock_guard lk(g.mu); g.copied_flash = true; }
        std::thread([] {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            { std::lock_guard lk(g.mu); g.copied_flash = false; }
            if (g_hwnd) PostMessageW(g_hwnd, WM_REFRESH_UI, 0, 0);
        }).detach();
    } else if (id == "logs") {
        if (fs::exists(g_log_file)) {
            ShellExecuteW(nullptr, L"open", g_log_file.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else {
            std::lock_guard lk(g.mu);
            g.error_msg = "No Lenano CUDA log file written yet.";
        }
    } else if (id == "quit") {
        DestroyWindow(g_hwnd);
    }
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

void show_context_menu() {
    HMENU m = CreatePopupMenu();
    bool stopped;
    { std::lock_guard lk(g.mu); stopped = (g.phase == Phase::Stopped); }
    AppendMenuW(m, MF_STRING, CMD_OPEN_PANEL, L"Open Lenano CUDA Panel");
    AppendMenuW(m, MF_STRING, CMD_TOGGLE_SERVER, stopped ? L"Start Server" : L"Stop Server");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CMD_OPEN_DASHBOARD, L"Open Monitor Dashboard");
    AppendMenuW(m, MF_STRING, CMD_COPY_API, L"Copy API URL (http://127.0.0.1:8080/v1)");
    AppendMenuW(m, MF_STRING, CMD_OPEN_LOGS, L"Open Server Logs");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CMD_QUIT_ONLY, L"Quit Tray (keep server running)");
    AppendMenuW(m, MF_STRING, CMD_STOP_AND_QUIT, L"Stop Server && Quit");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);
    UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_hwnd, nullptr);
    DestroyMenu(m);

    if (cmd == CMD_OPEN_PANEL) show_panel_near_tray();
    else if (cmd == CMD_TOGGLE_SERVER) handle_click("toggle");
    else if (cmd == CMD_OPEN_DASHBOARD) handle_click("dashboard");
    else if (cmd == CMD_COPY_API) handle_click("copy_api");
    else if (cmd == CMD_OPEN_LOGS) handle_click("logs");
    else if (cmd == CMD_QUIT_ONLY) DestroyWindow(g_hwnd);
    else if (cmd == CMD_STOP_AND_QUIT) { stop_server_sync(); DestroyWindow(g_hwnd); }
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT:
        paint_panel(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_REFRESH_UI:
        update_tray_icon();
        if (IsWindowVisible(hwnd)) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_TRAYICON:
        if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == WM_LBUTTONDBLCLK) {
            if (IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_HIDE);
            else show_panel_near_tray();
        } else if (LOWORD(lp) == WM_RBUTTONUP) {
            show_context_menu();
        }
        return 0;
    case WM_MOUSEMOVE: {
        float mx = GET_X_LPARAM(lp) / g_dpi_scale;
        float my = GET_Y_LPARAM(lp) / g_dpi_scale;
        std::string next_hover;
        for (const auto & h : g_hits) {
            if (h.enabled && h.rect.Contains(mx, my)) { next_hover = h.id; break; }
        }
        if (next_hover != g_hover_id) {
            g_hover_id = next_hover;
            SetCursor(LoadCursorW(nullptr, next_hover.empty() ? IDC_ARROW : IDC_HAND));
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        float mx = GET_X_LPARAM(lp) / g_dpi_scale;
        float my = GET_Y_LPARAM(lp) / g_dpi_scale;
        for (const auto & h : g_hits) {
            if (h.enabled && h.rect.Contains(mx, my)) {
                handle_click(h.id);
                break;
            }
        }
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) {
            ShowWindow(hwnd, SW_HIDE);
        }
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) ShowWindow(hwnd, SW_HIDE);
        return 0;
    case WM_DESTROY:
        g_running = false;
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    // Single-instance mutex
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, L"Local\\LenanoCudaTraySingleton");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    GdiplusStartupInput gsi;
    ULONG_PTR gdipToken = 0;
    GdiplusStartup(&gdipToken, &gsi, nullptr);

    resolve_paths();
    load_prefs();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"LenanoCudaTrayClass";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);

    HDC screenDC = GetDC(nullptr);
    g_dpi_scale = float(GetDeviceCaps(screenDC, LOGPIXELSX)) / 96.0f;
    ReleaseDC(nullptr, screenDC);

    int w = int(std::round(kWinW * g_dpi_scale));
    int h = int(std::round(kWinH * g_dpi_scale));
    g_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, wc.lpszClassName, L"Lenano CUDA",
                             WS_POPUP, 0, 0, w, h, nullptr, nullptr, hInst, nullptr);

    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    DWORD corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(g_hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    g_icon_ready = make_tray_icon(cRuby);
    g_icon_busy = make_tray_icon(cAmber);
    g_icon_stopped = make_tray_icon(cMuted);

    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_hwnd;
    g_nid.uID = ID_TRAY_ICON;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAYICON;
    g_nid.hIcon = g_icon_stopped;
    wcscpy_s(g_nid.szTip, L"Lenano CUDA — Mistral 5 Nano");
    Shell_NotifyIconW(NIM_ADD, &g_nid);

    g_poll_thread = std::thread([] {
        while (g_running.load()) {
            poll_server_once();
            if (g_hwnd) PostMessageW(g_hwnd, WM_REFRESH_UI, 0, 0);
            bool fast = false;
            {
                std::lock_guard lk(g.mu);
                fast = IsWindowVisible(g_hwnd) || !g.operation.empty() || g.phase == Phase::Starting || g.is_busy;
            }
            for (int i = 0; i < (fast ? 10 : 35) && g_running.load(); i++) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
    });

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_running = false;
    if (g_poll_thread.joinable()) g_poll_thread.join();
    if (g_icon_ready) DestroyIcon(g_icon_ready);
    if (g_icon_busy) DestroyIcon(g_icon_busy);
    if (g_icon_stopped) DestroyIcon(g_icon_stopped);
    GdiplusShutdown(gdipToken);
    if (hMutex) CloseHandle(hMutex);
    return 0;
}
