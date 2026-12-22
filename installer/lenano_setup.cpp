// Lenano CUDA Setup Wizard (LenanoCUDA-Setup.exe)
// Single-file zero-dependency Win32 + GDI+ + DWM dark Obsidian & Crimson Red GUI installer.
// Automatically fetches the repository, bootstraps portable MSVC 14.42 + Win11 SDK + CUDA 12.8.1
// + Git + CMake + Ninja (zero UAC), compiles lenano-cuda-server.exe & lenano-tray.exe,
// downloads Mistral 5 Nano, creates shortcuts, and connects Mistral Vibe Desktop/CLI if installed.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <winhttp.h>
#include <objidl.h>
#include <gdiplus.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <mutex>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "winhttp.lib")

namespace fs = std::filesystem;
using namespace Gdiplus;

namespace {

constexpr int kW = 780;
constexpr int kH = 560;
constexpr int kSideW = 216;

constexpr UINT WM_WIZ_UPDATE = WM_APP + 10;
constexpr UINT WM_WIZ_LOG    = WM_APP + 11;
constexpr UINT WM_WIZ_DONE   = WM_APP + 12;
constexpr UINT WM_WIZ_REMOTE = WM_APP + 13;

constexpr const char * kSetupExeVersion = "0.2.2";

constexpr int ID_EDIT_DIR    = 101;
constexpr int ID_EDIT_LOG    = 102;
constexpr int ID_EDIT_REPORT = 103;

// Obsidian + Crimson Red palette (exact Lenano design language)
const Color cInk(255, 19, 12, 14);
const Color cSide(255, 14, 9, 11);
const Color cSlate(255, 32, 20, 23);
const Color cSlateHi(255, 45, 29, 33);
const Color cText(255, 246, 239, 241);
const Color cMuted(255, 178, 156, 162);
const Color cCrimson(255, 239, 68, 68);
const Color cRuby(255, 248, 113, 113);
const Color cAmber(255, 255, 189, 92);
const Color cGreen(255, 74, 222, 128);
const Color cRule(32, 255, 255, 255);
const Color cBadgeBg(44, 239, 68, 68);

const COLORREF rgbInk   = RGB(19, 12, 14);
const COLORREF rgbSlate = RGB(32, 20, 23);
const COLORREF rgbText  = RGB(246, 239, 241);
const COLORREF rgbLogBg = RGB(12, 8, 9);
const COLORREF rgbLogFg = RGB(224, 212, 216);

enum class Page { Welcome = 0, Options = 1, Installing = 2, Complete = 3 };

struct HitBox {
    RectF rect;
    std::string id;
    bool enabled = true;
};

struct HardwareInfo {
    std::wstring gpu_name = L"Detecting NVIDIA GPU...";
    std::wstring gpu_vram = L"—";
    std::wstring cuda_sm  = L"89";
    std::wstring ram_info = L"—";
    std::wstring disk_info = L"—";
    bool has_nvidia = false;
    bool has_vibe = false;
};

struct WizardState {
    std::mutex mu;
    Page page = Page::Welcome;
    HardwareInfo hw;

    // User options
    std::wstring install_dir;
    std::wstring report_url;
    std::wstring host_name;
    int variant_idx = 0; // 0=iq3_xxs, 1=apex_mini, 2=heretic_iq3, 3=skip
    bool opt_shortcuts = true;
    bool opt_vibe = true;
    bool opt_launch_tray = true;

    // Live install progress
    int active_step = 0; // 0..5
    double progress = 0.0; // 0.0 .. 1.0
    std::wstring stage_title = L"Preparing installation...";
    std::wstring stage_detail = L"";
    bool finished = false;
    bool success = false;
    bool cancelled = false;
    bool auto_start = false;
    bool installing = false;
    std::wstring error_summary;
    std::wstring vibe_status = L"Not detected";
    bool copied_log = false;
    std::vector<std::string> pending_remote_lines;
    std::string full_log_utf8;
};

WizardState g;
HWND g_hwnd = nullptr;
HWND g_edit_dir = nullptr;
HWND g_edit_log = nullptr;
HWND g_edit_report = nullptr;
HFONT g_font_ui = nullptr;
HFONT g_font_mono = nullptr;
HBRUSH g_br_slate = nullptr;
HBRUSH g_br_log = nullptr;
float g_dpi = 1.0f;
std::vector<HitBox> g_hits;
std::string g_hover;
std::atomic<bool> g_cancel{false};
std::atomic<bool> g_app_alive{true};
std::atomic<bool> g_remote_busy{false};
HANDLE g_job = nullptr;
std::thread g_worker;
std::thread g_reporter;
fs::path g_setup_log_file;
std::wstring g_pending_update_url;

void post_log(const std::wstring & line);
void trigger_install_start(bool from_controls);
std::wstring widen(const std::string & s);

std::string narrow(const std::wstring & w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::string json_escape(const std::string & s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
        else out.push_back(char(c));
    }
    return out;
}

std::string json_get_string(const std::string & body, const std::string & key) {
    std::string pat = "\"" + key + "\"";
    size_t pos = body.find(pat);
    if (pos == std::string::npos) return {};
    pos = body.find(':', pos + pat.size());
    if (pos == std::string::npos) return {};
    pos++;
    while (pos < body.size() && (body[pos] == ' ' || body[pos] == '\t')) pos++;
    if (pos >= body.size() || body[pos] != '"') return {};
    pos++;
    std::string out;
    while (pos < body.size() && body[pos] != '"') {
        if (body[pos] == '\\' && pos + 1 < body.size()) {
            pos++;
            if (body[pos] == 'n') out.push_back('\n');
            else if (body[pos] == 'r') out.push_back('\r');
            else if (body[pos] == 't') out.push_back('\t');
            else out.push_back(body[pos]);
        } else {
            out.push_back(body[pos]);
        }
        pos++;
    }
    return out;
}

std::string http_post_json(const std::wstring & url, const std::string & body) {
    if (url.empty()) return {};
    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{}, path[1024]{};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath  = path; uc.dwUrlPathLength  = 1024;
    if (!WinHttpCrackUrl(url.c_str(), DWORD(url.size()), 0, &uc)) return {};

    std::string resp;
    HINTERNET hSess = WinHttpOpen(L"LenanoSetup/0.2.2", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
    if (!hSess) return {};
    WinHttpSetTimeouts(hSess, 1000, 1200, 1500, 2000);
    HINTERNET hConn = WinHttpConnect(hSess, host, uc.nPort, 0);
    if (hConn) {
        DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET hReq = WinHttpOpenRequest(hConn, L"POST", path[0] ? path : L"/api/report", nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (hReq) {
            LPCWSTR hdr = L"Content-Type: application/json\r\n";
            if (WinHttpSendRequest(hReq, hdr, -1L, const_cast<char *>(body.data()), DWORD(body.size()), DWORD(body.size()), 0) &&
                WinHttpReceiveResponse(hReq, nullptr)) {
                DWORD avail = 0;
                while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0 && resp.size() < 65536) {
                    std::string chunk(avail, '\0');
                    DWORD got = 0;
                    if (WinHttpReadData(hReq, chunk.data(), avail, &got) && got > 0) {
                        resp.append(chunk.data(), got);
                    } else {
                        break;
                    }
                }
            }
            WinHttpCloseHandle(hReq);
        }
        WinHttpCloseHandle(hConn);
    }
    WinHttpCloseHandle(hSess);
    return resp;
}

void flush_remote_report(bool reset_log = false) {
    std::wstring url;
    std::string payload;
    {
        std::lock_guard lk(g.mu);
        url = g.report_url;
        if (url.empty()) return;
        std::ostringstream os;
        os << "{\"session_id\":\"" << json_escape(narrow(g.host_name))
           << "\",\"host\":\"" << json_escape(narrow(g.host_name))
           << "\",\"exe_version\":\"" << kSetupExeVersion
           << "\",\"gpu\":\"" << json_escape(narrow(g.hw.gpu_name))
           << "\",\"vram\":\"" << json_escape(narrow(g.hw.gpu_vram))
           << "\",\"ram\":\"" << json_escape(narrow(g.hw.ram_info))
           << "\",\"disk\":\"" << json_escape(narrow(g.hw.disk_info))
           << "\",\"install_dir\":\"" << json_escape(narrow(g.install_dir))
           << "\",\"stage\":\"" << json_escape(narrow(g.stage_title))
           << "\",\"detail\":\"" << json_escape(narrow(g.stage_detail))
           << "\",\"step\":" << g.active_step
           << ",\"progress\":" << std::fixed << std::setprecision(4) << g.progress
           << ",\"installing\":" << (g.installing ? "true" : "false")
           << ",\"finished\":" << (g.finished ? "true" : "false")
           << ",\"success\":" << (g.success ? "true" : "false")
           << ",\"error\":\"" << json_escape(narrow(g.error_summary))
           << "\",\"vibe\":\"" << json_escape(narrow(g.vibe_status))
           << "\",\"reset_log\":" << (reset_log ? "true" : "false")
           << ",\"lines\":[";
        for (size_t i = 0; i < g.pending_remote_lines.size(); i++) {
            if (i) os << ',';
            os << '"' << json_escape(g.pending_remote_lines[i]) << '"';
        }
        os << "]}";
        g.pending_remote_lines.clear();
        payload = os.str();
    }
    std::string resp = http_post_json(url, payload);
    if (!resp.empty() && !g_remote_busy.load()) {
        std::string cmd = json_get_string(resp, "command");
        if (cmd == "retry") {
            g_remote_busy = true;
            if (g_hwnd) PostMessageW(g_hwnd, WM_WIZ_REMOTE, 1, 0);
        } else if (cmd == "self_update") {
            std::string uurl = json_get_string(resp, "update_url");
            if (uurl.empty()) uurl = "https://github.com/Padino/lenano-cuda/releases/latest/download/LenanoCUDA-Setup.exe";
            {
                std::lock_guard lk(g.mu);
                g_pending_update_url = widen(uurl);
            }
            g_remote_busy = true;
            if (g_hwnd) PostMessageW(g_hwnd, WM_WIZ_REMOTE, 2, 0);
        }
    }
}

void perform_self_update_and_relaunch(const std::wstring & update_url) {
    post_log(L"[Remote] Downloading latest LenanoCUDA-Setup.exe from " + update_url + L"...");
    flush_remote_report(false);

    wchar_t curExe[MAX_PATH]{}, tmpDir[MAX_PATH]{};
    GetModuleFileNameW(nullptr, curExe, MAX_PATH);
    GetTempPathW(MAX_PATH, tmpDir);
    std::wstring newExe = std::wstring(tmpDir) + L"LenanoCUDA-Setup-update.exe";
    std::wstring batPath = std::wstring(tmpDir) + L"lenano-self-update.cmd";

    // Download new exe via curl.exe and verify PE header ("MZ")
    std::wstring ps = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -Command \""
        L"$ErrorActionPreference='Stop'; "
        L"$dst='" + newExe + L"'; "
        L"Remove-Item -Force -ErrorAction SilentlyContinue $dst; "
        L"& curl.exe -fL --retry 5 -o $dst '" + update_url + L"'; "
        L"$b=[IO.File]::ReadAllBytes($dst); "
        L"if ($b.Length -lt 65536 -or $b[0] -ne 0x4D -or $b[1] -ne 0x5A) { throw 'Invalid EXE downloaded'; } "
        L"Write-Host ('Downloaded updated LenanoCUDA-Setup.exe (' + $b.Length + ' bytes)')\"";

    STARTUPINFOW si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = ps;
    DWORD exitCode = 1;
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 120000);
        GetExitCodeProcess(pi.hProcess, &exitCode);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }

    if (exitCode != 0 || !fs::exists(newExe)) {
        post_log(L"[Remote] Self-update download failed. Staying on current version.");
        g_remote_busy = false;
        flush_remote_report(false);
        return;
    }

    std::wstring dir, rep;
    int varIdx = 0;
    bool sh = true, vb = true, ln = true;
    {
        std::lock_guard lk(g.mu);
        dir = g.install_dir;
        rep = g.report_url;
        varIdx = g.variant_idx;
        sh = g.opt_shortcuts;
        vb = g.opt_vibe;
        ln = g.opt_launch_tray;
    }

    std::wstring args = L"--auto-start --dir \"" + dir + L"\" --variant " + std::to_wstring(varIdx);
    if (!rep.empty()) args += L" --report-url \"" + rep + L"\"";
    if (!sh) args += L" --no-shortcuts";
    if (!vb) args += L" --no-vibe";
    if (!ln) args += L" --no-launch";

    // Write detached relaunch script that retries replacing current exe (or falls back to newExe) and restarts with --auto-start
    {
        std::ofstream f(batPath, std::ios::binary | std::ios::trunc);
        f << "@echo off\r\n"
          << "ping -n 2 127.0.0.1 >nul\r\n"
          << "for /L %%i in (1,1,8) do (\r\n"
          << "  move /y \"" << narrow(newExe) << "\" \"" << narrow(curExe) << "\" >nul 2>&1\r\n"
          << "  if not exist \"" << narrow(newExe) << "\" goto run_cur\r\n"
          << "  ping -n 2 127.0.0.1 >nul\r\n"
          << ")\r\n"
          << "start \"\" \"" << narrow(newExe) << "\" " << narrow(args) << "\r\n"
          << "goto done\r\n"
          << ":run_cur\r\n"
          << "start \"\" \"" << narrow(curExe) << "\" " << narrow(args) << "\r\n"
          << ":done\r\n"
          << "del \"%~f0\" >nul 2>&1\r\n";
    }

    post_log(L"[Remote] Relaunching updated LenanoCUDA-Setup.exe with --auto-start...");
    flush_remote_report(false);

    // Detach relauncher outside our Job object so closing this window won't kill it
    std::wstring batCmd = L"cmd.exe /c \"" + batPath + L"\"";
    STARTUPINFOW si2{}; si2.cb = sizeof(si2); si2.dwFlags = STARTF_USESHOWWINDOW; si2.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi2{};
    if (CreateProcessW(nullptr, batCmd.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW | CREATE_BREAKAWAY_FROM_JOB | DETACHED_PROCESS,
                       nullptr, nullptr, &si2, &pi2)) {
        CloseHandle(pi2.hThread);
        CloseHandle(pi2.hProcess);
        PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
    } else if (CreateProcessW(nullptr, batCmd.data(), nullptr, nullptr, FALSE,
                              CREATE_NO_WINDOW | DETACHED_PROCESS,
                              nullptr, nullptr, &si2, &pi2)) {
        CloseHandle(pi2.hThread);
        CloseHandle(pi2.hProcess);
        PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
    } else {
        post_log(L"[Remote] Failed to spawn relauncher.");
        g_remote_busy = false;
    }
}

std::wstring widen(const std::string & s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
    if (n <= 0) {
        n = MultiByteToWideChar(CP_ACP, 0, s.c_str(), int(s.size()), nullptr, 0);
        std::wstring w(n, L'\0');
        MultiByteToWideChar(CP_ACP, 0, s.c_str(), int(s.size()), w.data(), n);
        return w;
    }
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
    return w;
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) i++;
    return s.substr(i);
}

std::string run_capture(const std::wstring & cmdline, DWORD timeout_ms = 5000) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE hRd = nullptr, hWr = nullptr;
    if (!CreatePipe(&hRd, &hWr, &sa, 0)) return {};
    SetHandleInformation(hRd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hWr;
    si.hStdError = hWr;

    std::wstring cmd = cmdline;
    PROCESS_INFORMATION pi{};
    std::string out;
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(hWr);
        hWr = nullptr;
        char buf[1024];
        DWORD got = 0;
        auto deadline = GetTickCount64() + timeout_ms;
        while (GetTickCount64() < deadline) {
            DWORD avail = 0;
            if (PeekNamedPipe(hRd, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                if (ReadFile(hRd, buf, sizeof(buf), &got, nullptr) && got > 0) out.append(buf, got);
            } else if (WaitForSingleObject(pi.hProcess, 40) == WAIT_OBJECT_0) {
                while (ReadFile(hRd, buf, sizeof(buf), &got, nullptr) && got > 0) out.append(buf, got);
                break;
            }
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    if (hWr) CloseHandle(hWr);
    CloseHandle(hRd);
    return out;
}

bool detect_mistral_vibe() {
    wchar_t * prof = _wgetenv(L"USERPROFILE");
    wchar_t * local = _wgetenv(L"LOCALAPPDATA");
    wchar_t * roaming = _wgetenv(L"APPDATA");
    wchar_t * pf = _wgetenv(L"ProgramFiles");
    std::vector<fs::path> dirs;
    if (prof) dirs.push_back(fs::path(prof) / L".vibe");
    if (local) {
        dirs.push_back(fs::path(local) / L"Programs" / L"Mistral Vibe");
        dirs.push_back(fs::path(local) / L"Mistral Vibe");
        dirs.push_back(fs::path(local) / L"vibe");
    }
    if (roaming) {
        dirs.push_back(fs::path(roaming) / L"Mistral Vibe");
        dirs.push_back(fs::path(roaming) / L"vibe");
    }
    if (pf) dirs.push_back(fs::path(pf) / L"Mistral Vibe");
    for (const auto & d : dirs) {
        std::error_code ec;
        if (fs::exists(d, ec)) return true;
    }
    std::string w = run_capture(L"cmd.exe /c where vibe.exe vibe-acp.exe 2>nul", 2000);
    return !trim(w).empty();
}

void probe_system() {
    HardwareInfo hw;
    // RAM
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        double tot = double(ms.ullTotalPhys) / 1073741824.0;
        double avl = double(ms.ullAvailPhys) / 1073741824.0;
        std::wostringstream os;
        os << std::fixed << std::setprecision(1) << tot << L" GiB total (" << avl << L" GiB free)";
        hw.ram_info = os.str();
    }
    // GPU via nvidia-smi
    std::string smi = trim(run_capture(L"nvidia-smi --query-gpu=name,memory.total,compute_cap --format=csv,noheader,nounits", 3500));
    if (!smi.empty() && smi.find("not recognized") == std::string::npos && smi.find(',') != std::string::npos) {
        size_t p1 = smi.find(',');
        size_t p2 = smi.find(',', p1 + 1);
        if (p1 != std::string::npos && p2 != std::string::npos) {
            hw.has_nvidia = true;
            hw.gpu_name = widen(trim(smi.substr(0, p1)));
            std::string mb = trim(smi.substr(p1 + 1, p2 - p1 - 1));
            std::string cap = trim(smi.substr(p2 + 1));
            size_t nl = cap.find('\n');
            if (nl != std::string::npos) cap = trim(cap.substr(0, nl));
            double gb = 0;
            try { gb = std::stod(mb) / 1024.0; } catch (...) {}
            std::wostringstream vos;
            vos << std::fixed << std::setprecision(1) << gb << L" GiB VRAM (SM " << widen(cap) << L")";
            hw.gpu_vram = vos.str();
            cap.erase(std::remove(cap.begin(), cap.end(), '.'), cap.end());
            if (!cap.empty()) hw.cuda_sm = widen(cap);
        }
    } else {
        hw.gpu_name = L"No NVIDIA GPU detected (install NVIDIA driver first)";
        hw.gpu_vram = L"—";
    }
    hw.has_vibe = detect_mistral_vibe();

    // Default install directory: if running inside an existing repo, use it; else pick drive with most free space or USERPROFILE\lenano-cuda
    wchar_t exe_buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
    fs::path exe_dir = fs::path(exe_buf).parent_path();
    std::wstring def_dir;
    for (const auto & cand : {exe_dir, exe_dir.parent_path(), exe_dir.parent_path().parent_path()}) {
        std::error_code ec;
        if (fs::exists(cand / L"CMakeLists.txt", ec) && fs::exists(cand / L"install.ps1", ec)) {
            def_dir = cand.wstring();
            break;
        }
    }
    if (def_dir.empty()) {
        wchar_t * prof = _wgetenv(L"USERPROFILE");
        def_dir = (prof ? fs::path(prof) : fs::path(L"C:\\")) / L"lenano-cuda";
    }

    // Free space on target drive
    ULARGE_INTEGER freeB{}, totB{};
    std::wstring rootDrive = def_dir.size() >= 3 ? def_dir.substr(0, 3) : L"C:\\";
    if (GetDiskFreeSpaceExW(rootDrive.c_str(), &freeB, &totB, nullptr)) {
        std::wostringstream dos;
        dos << std::fixed << std::setprecision(1) << (double(freeB.QuadPart) / 1e9) << L" GB free on " << rootDrive;
        hw.disk_info = dos.str();
    }

    {
        std::lock_guard lk(g.mu);
        g.hw = hw;
        if (g.install_dir.empty()) g.install_dir = def_dir;
        g.vibe_status = hw.has_vibe ? L"Detected (will connect automatically)" : L"Not detected";
    }
    if (g_hwnd) PostMessageW(g_hwnd, WM_WIZ_UPDATE, 0, 0);
}

void post_log(const std::wstring & line) {
    std::string u8 = narrow(line);
    {
        std::lock_guard lk(g.mu);
        g.full_log_utf8 += u8 + "\r\n";
        g.pending_remote_lines.push_back(u8);
        if (!g_setup_log_file.empty()) {
            std::ofstream lf(g_setup_log_file, std::ios::binary | std::ios::app);
            if (lf) lf << u8 << "\n";
        }
    }
    if (!g_hwnd) return;
    auto * copy = new std::wstring(line);
    PostMessageW(g_hwnd, WM_WIZ_LOG, 0, reinterpret_cast<LPARAM>(copy));
}

void set_progress(int step, double frac, const std::wstring & title, const std::wstring & detail = L"") {
    {
        std::lock_guard lk(g.mu);
        g.active_step = step;
        g.progress = std::clamp(frac, 0.0, 1.0);
        if (!title.empty()) g.stage_title = title;
        g.stage_detail = detail;
    }
    if (g_hwnd) PostMessageW(g_hwnd, WM_WIZ_UPDATE, 0, 0);
}

// Execute a command with live stdout/stderr streaming + Job Object cleanup on cancel
int run_streamed(const std::wstring & cmdline, const std::wstring & workdir,
                 std::function<void(const std::string &)> on_line) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE hRd = nullptr, hWr = nullptr;
    if (!CreatePipe(&hRd, &hWr, &sa, 0)) return -1;
    SetHandleInformation(hRd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hWr;
    si.hStdError = hWr;
    si.hStdInput = nullptr;

    std::wstring cmd = cmdline;
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | CREATE_SUSPENDED,
                             nullptr, workdir.empty() ? nullptr : workdir.c_str(), &si, &pi);
    CloseHandle(hWr);
    if (!ok) {
        CloseHandle(hRd);
        return -1;
    }
    if (g_job) AssignProcessToJobObject(g_job, pi.hProcess);
    ResumeThread(pi.hThread);

    std::string pending;
    char buf[1024];
    DWORD got = 0;
    while (!g_cancel.load()) {
        DWORD avail = 0;
        if (PeekNamedPipe(hRd, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            if (!ReadFile(hRd, buf, std::min<DWORD>(sizeof(buf), avail), &got, nullptr) || got == 0) break;
            pending.append(buf, got);
            size_t pos = 0;
            while ((pos = pending.find_first_of("\r\n")) != std::string::npos) {
                std::string ln = trim(pending.substr(0, pos));
                pending.erase(0, pos + 1);
                if (!ln.empty()) on_line(ln);
            }
        } else {
            if (WaitForSingleObject(pi.hProcess, 40) == WAIT_OBJECT_0) {
                while (PeekNamedPipe(hRd, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                    if (!ReadFile(hRd, buf, std::min<DWORD>(sizeof(buf), avail), &got, nullptr) || got == 0) break;
                    pending.append(buf, got);
                }
                if (!trim(pending).empty()) on_line(trim(pending));
                break;
            }
        }
    }

    DWORD exitCode = 1;
    if (g_cancel.load()) {
        TerminateProcess(pi.hProcess, 99);
        exitCode = 99;
    } else {
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &exitCode);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(hRd);
    return int(exitCode);
}

void run_installation_worker() {
    std::wstring dir;
    int varIdx;
    bool doShortcuts, doVibe;
    std::wstring smArch;
    {
        std::lock_guard lk(g.mu);
        dir = g.install_dir;
        varIdx = g.variant_idx;
        doShortcuts = g.opt_shortcuts;
        doVibe = g.opt_vibe;
        smArch = g.hw.cuda_sm;
    }

    const wchar_t * variants[4] = {L"iq3_xxs", L"apex_mini", L"heretic_iq3", L""};
    const bool skipModel = (varIdx == 3);
    const std::wstring variant = variants[varIdx];

    std::error_code ec;
    fs::create_directories(dir, ec);
    fs::create_directories(fs::path(dir) / L"logs", ec);
    {
        std::lock_guard lk(g.mu);
        g_setup_log_file = fs::path(dir) / L"logs" / L"setup.log";
        std::ofstream trunc(g_setup_log_file, std::ios::binary | std::ios::trunc);
        g.full_log_utf8.clear();
        g.pending_remote_lines.clear();
        g.installing = true;
    }
    flush_remote_report(true);

    // Step 1: Fetch / refresh repository files using robocopy /E (never nests folders in PS 5.1, preserves toolchain/models/build/third_party)
    set_progress(0, 0.04, L"Syncing Lenano CUDA repository...", dir);
    if (!fs::exists(fs::path(dir) / L".git")) {
        post_log(L"[Setup] Downloading latest Lenano CUDA scripts & sources from GitHub...");
        std::wstring ps = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -Command \""
            L"$ErrorActionPreference='Stop'; "
            L"$dst='" + dir + L"'; "
            L"foreach ($d in @('scripts','patches','src','include','apps','web','windows-tray','installer','tools')) { "
            L"  $nest=Join-Path $dst ($d+'\\'+$d); "
            L"  if (Test-Path $nest) { Remove-Item -Recurse -Force $nest -ErrorAction SilentlyContinue } "
            L"}; "
            L"$z=Join-Path $env:TEMP 'lenano-cuda-main.zip'; "
            L"& curl.exe -fL --retry 5 -o $z 'https://github.com/Padino/lenano-cuda/archive/refs/heads/main.zip'; "
            L"$t=Join-Path $env:TEMP ('lenano-ext-'+(Get-Random)); "
            L"Expand-Archive -Path $z -DestinationPath $t -Force; "
            L"$in=Get-ChildItem $t -Directory | Select-Object -First 1; "
            L"& robocopy.exe $in.FullName $dst /E /NFL /NDL /NJH /NJS /NP | Out-Null; "
            L"if ($LASTEXITCODE -ge 8) { throw ('robocopy sync failed with code '+$LASTEXITCODE) }; "
            L"Remove-Item -Recurse -Force $t,$z -ErrorAction SilentlyContinue; "
            L"Write-Host 'Repository synced successfully.'\"";
        int rc = run_streamed(ps, L"", [](const std::string & ln) {
            post_log(widen(ln));
        });
        if (rc != 0) {
            std::lock_guard lk(g.mu);
            g.installing = false; g.finished = true; g.success = false;
            g.cancelled = g_cancel.load();
            g.error_summary = g_cancel.load() ? L"Installation cancelled." : L"Failed to download Lenano CUDA repository.";
            flush_remote_report(false);
            PostMessageW(g_hwnd, WM_WIZ_DONE, 0, 0);
            return;
        }
    } else {
        post_log(L"[Setup] Using existing Git checkout at " + dir);
    }

    // Step 2: Bootstrap portable toolchain (Git, CMake, Ninja, MSVC 14.42 + Win11 SDK, CUDA 12.8.1)
    set_progress(1, 0.12, L"Preparing build toolchain (MSVC, Win11 SDK, CUDA 12.8.1)...", L"Zero UAC — official Microsoft & NVIDIA packages");
    {
        std::wstring ps = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" +
                          (fs::path(dir) / L"scripts" / L"bootstrap-toolchain.ps1").wstring() +
                          L"\" -Root \"" + dir + L"\"";
        double sub = 0.12;
        int rc = run_streamed(ps, dir, [&](const std::string & ln) {
            post_log(widen(ln));
            if (ln.find("Git") != std::string::npos) sub = std::max(sub, 0.15);
            else if (ln.find("CMake") != std::string::npos) sub = std::max(sub, 0.18);
            else if (ln.find("Ninja") != std::string::npos) sub = std::max(sub, 0.20);
            else if (ln.find("MSVC") != std::string::npos) sub = std::max(sub, 0.26);
            else if (ln.find("Windows") != std::string::npos || ln.find("Unpacking") != std::string::npos) sub = std::max(sub, 0.34);
            else if (ln.find("CUDA") != std::string::npos || ln.find("libcublas") != std::string::npos) sub = std::max(sub, 0.42);
            set_progress(1, sub, L"Preparing build toolchain (MSVC, Win11 SDK, CUDA 12.8.1)...", widen(ln));
        });
        if (rc != 0) {
            {
                std::lock_guard lk(g.mu);
                g.installing = false; g.finished = true; g.success = false;
                g.cancelled = g_cancel.load();
                g.error_summary = g_cancel.load() ? L"Installation cancelled." : L"Toolchain bootstrap failed. Check the log above.";
            }
            flush_remote_report(false);
            PostMessageW(g_hwnd, WM_WIZ_DONE, 0, 0);
            return;
        }
    }

    // Step 3: Build lenano-cuda-server.exe & lenano-tray.exe
    set_progress(2, 0.46, L"Compiling Lenano CUDA Engine & Windows Tray (SM " + smArch + L")...", L"Configuring CMake & Ninja");
    SetEnvironmentVariableW(L"LENANO_CUDA_ARCH", smArch.c_str());
    {
        std::wstring ps = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" +
                          (fs::path(dir) / L"scripts" / L"build-windows.ps1").wstring() + L"\"";
        std::regex ninja_re(R"(\[(\d+)/(\d+)\])");
        int rc = run_streamed(ps, dir, [&](const std::string & ln) {
            post_log(widen(ln));
            std::smatch m;
            if (std::regex_search(ln, m, ninja_re)) {
                int cur = std::stoi(m[1].str());
                int tot = std::max(1, std::stoi(m[2].str()));
                double frac = 0.48 + 0.27 * (double(cur) / double(tot));
                set_progress(2, frac, L"Compiling Lenano CUDA Engine & Windows Tray (SM " + smArch + L")...",
                             L"Build step " + std::to_wstring(cur) + L" / " + std::to_wstring(tot));
            }
        });
        if (rc != 0) {
            {
                std::lock_guard lk(g.mu);
                g.installing = false; g.finished = true; g.success = false;
                g.cancelled = g_cancel.load();
                g.error_summary = g_cancel.load() ? L"Installation cancelled." : L"CUDA compilation failed. Check the log above.";
            }
            flush_remote_report(false);
            PostMessageW(g_hwnd, WM_WIZ_DONE, 0, 0);
            return;
        }
    }

    // Step 4: Download Mistral 5 Nano model (unless skipped)
    if (!skipModel) {
        set_progress(3, 0.76, L"Downloading Mistral 5 Nano (" + variant + L")...", L"Resumable download from Hugging Face");
        std::wstring ps = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" +
                          (fs::path(dir) / L"scripts" / L"download-model.ps1").wstring() +
                          L"\" -Variant " + variant;
        std::regex pct_re(R"(^\s*(\d{1,3})\s+)");
        int rc = run_streamed(ps, dir, [&](const std::string & ln) {
            std::smatch m;
            if (std::regex_search(ln, m, pct_re)) {
                int pct = std::clamp(std::stoi(m[1].str()), 0, 100);
                set_progress(3, 0.76 + 0.18 * (pct / 100.0),
                             L"Downloading Mistral 5 Nano (" + variant + L") — " + std::to_wstring(pct) + L"%",
                             widen(ln));
            } else {
                post_log(widen(ln));
            }
        });
        if (rc != 0) {
            {
                std::lock_guard lk(g.mu);
                g.installing = false; g.finished = true; g.success = false;
                g.cancelled = g_cancel.load();
                g.error_summary = g_cancel.load() ? L"Installation cancelled." : L"Model download failed. Re-run setup to resume.";
            }
            flush_remote_report(false);
            PostMessageW(g_hwnd, WM_WIZ_DONE, 0, 0);
            return;
        }
    } else {
        post_log(L"[Setup] Skipping model download as selected.");
    }

    // Step 5: Shortcuts + Mistral Vibe auto-connect
    set_progress(4, 0.95, L"Finalizing shortcuts & Mistral Vibe integration...", L"");
    if (doShortcuts) {
        std::wstring ps = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" +
                          (fs::path(dir) / L"scripts" / L"install-tray-shortcut.ps1").wstring() + L"\"";
        run_streamed(ps, dir, [](const std::string & ln) { post_log(widen(ln)); });
    }
    if (doVibe) {
        std::wstring ps = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" +
                          (fs::path(dir) / L"scripts" / L"configure-vibe.ps1").wstring() + L"\"";
        bool connected = false;
        run_streamed(ps, dir, [&](const std::string & ln) {
            post_log(widen(ln));
            if (ln.find("Connected Mistral Vibe") != std::string::npos || ln.find("Created Mistral Vibe") != std::string::npos) {
                connected = true;
            }
        });
        std::lock_guard lk(g.mu);
        g.vibe_status = connected ? L"Connected (Mistral 5 Nano -> lenano-cuda)" : L"Not detected (skipped)";
    }

    set_progress(5, 1.0, L"Lenano CUDA installed successfully!", L"Ready to launch");
    {
        std::lock_guard lk(g.mu);
        g.installing = false;
        g.finished = true;
        g.success = true;
        g.page = Page::Complete;
    }
    flush_remote_report(false);
    PostMessageW(g_hwnd, WM_WIZ_DONE, 0, 0);
}

// Drawing helpers
void add_round_rect(GraphicsPath & p, const RectF & r, float rad) {
    float d = rad * 2.0f;
    p.AddArc(r.X, r.Y, d, d, 180, 90);
    p.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    p.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    p.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    p.CloseFigure();
}

void fill_round(Graphics & gr, const RectF & r, float rad, Color fill, Color border = Color(0, 0, 0, 0)) {
    GraphicsPath p;
    add_round_rect(p, r, rad);
    SolidBrush b(fill);
    gr.FillPath(&b, &p);
    if (border.GetAlpha() > 0) {
        Pen pen(border, 1.0f);
        gr.DrawPath(&pen, &p);
    }
}

void draw_button(Graphics & gr, const RectF & r, const std::wstring & label, const std::string & id,
                 bool primary, bool enabled = true) {
    bool hov = enabled && (g_hover == id);
    Color bg = !enabled ? Color(255, 42, 30, 33)
             : primary ? (hov ? cRuby : cCrimson)
                       : (hov ? cSlateHi : cSlate);
    Color fg = enabled ? (primary ? Color(255, 255, 255, 255) : cText) : Color(120, 178, 156, 162);
    fill_round(gr, r, 7, bg, primary ? Color(0, 0, 0, 0) : cRule);
    Font f(L"Segoe UI", 9.5f, FontStyleBold, UnitPoint);
    SolidBrush br(fg);
    StringFormat sf; sf.SetAlignment(StringAlignmentCenter); sf.SetLineAlignment(StringAlignmentCenter);
    gr.DrawString(label.c_str(), -1, &f, r, &sf, &br);
    g_hits.push_back({r, id, enabled});
}

void draw_checkbox(Graphics & gr, float x, float y, float w, const std::wstring & label, bool checked, const std::string & id) {
    RectF box(x, y + 2, 16, 16);
    fill_round(gr, box, 4, checked ? cCrimson : cSide, checked ? cCrimson : Color(90, 255, 255, 255));
    if (checked) {
        Pen p(Color(255, 255, 255, 255), 2.0f);
        gr.DrawLine(&p, x + 4, y + 10, x + 7, y + 13);
        gr.DrawLine(&p, x + 7, y + 13, x + 13, y + 6);
    }
    Font f(L"Segoe UI", 9.0f, FontStyleRegular, UnitPoint);
    SolidBrush b(cText);
    gr.DrawString(label.c_str(), -1, &f, PointF(x + 24, y + 1), &b);
    g_hits.push_back({RectF(x, y, w, 22), id, true});
}

void update_child_controls() {
    Page pg;
    { std::lock_guard lk(g.mu); pg = g.page; }
    ShowWindow(g_edit_dir, pg == Page::Options ? SW_SHOW : SW_HIDE);
    ShowWindow(g_edit_report, pg == Page::Options ? SW_SHOW : SW_HIDE);
    ShowWindow(g_edit_log, pg == Page::Installing ? SW_SHOW : SW_HIDE);
    if (pg == Page::Options) {
        std::wstring d, u;
        { std::lock_guard lk(g.mu); d = g.install_dir; u = g.report_url; }
        SetWindowTextW(g_edit_dir, d.c_str());
        SetWindowTextW(g_edit_report, u.c_str());
    }
}

void paint_wizard(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    int W = rc.right - rc.left, H = rc.bottom - rc.top;

    Bitmap back(W, H, PixelFormat32bppARGB);
    Graphics gr(&back);
    gr.SetSmoothingMode(SmoothingModeAntiAlias);
    gr.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    gr.ScaleTransform(g_dpi, g_dpi);

    WizardState st;
    {
        std::lock_guard lk(g.mu);
        st.page = g.page;
        st.hw = g.hw;
        st.install_dir = g.install_dir;
        st.variant_idx = g.variant_idx;
        st.opt_shortcuts = g.opt_shortcuts;
        st.opt_vibe = g.opt_vibe;
        st.opt_launch_tray = g.opt_launch_tray;
        st.active_step = g.active_step;
        st.progress = g.progress;
        st.stage_title = g.stage_title;
        st.stage_detail = g.stage_detail;
        st.finished = g.finished;
        st.success = g.success;
        st.cancelled = g.cancelled;
        st.error_summary = g.error_summary;
        st.vibe_status = g.vibe_status;
        st.copied_log = g.copied_log;
    }

    g_hits.clear();

    Font fBrand(L"Segoe UI", 16.0f, FontStyleBold, UnitPoint);
    Font fH1(L"Segoe UI", 15.0f, FontStyleBold, UnitPoint);
    Font fSec(L"Segoe UI", 9.5f, FontStyleBold, UnitPoint);
    Font fBody(L"Segoe UI", 9.0f, FontStyleRegular, UnitPoint);
    Font fSmall(L"Segoe UI", 8.2f, FontStyleRegular, UnitPoint);
    Font fMono(L"Cascadia Mono", 8.5f, FontStyleRegular, UnitPoint);

    SolidBrush bText(cText), bMuted(cMuted), bRuby(cRuby), bAmber(cAmber), bGreen(cGreen), bWhite(Color(255, 255, 255, 255));
    StringFormat sfLeft; sfLeft.SetAlignment(StringAlignmentNear); sfLeft.SetLineAlignment(StringAlignmentCenter);
    StringFormat sfRight; sfRight.SetAlignment(StringAlignmentFar); sfRight.SetLineAlignment(StringAlignmentCenter);
    StringFormat sfCenter; sfCenter.SetAlignment(StringAlignmentCenter); sfCenter.SetLineAlignment(StringAlignmentCenter);

    // Main canvas & Sidebar
    gr.Clear(cInk);
    {
        SolidBrush bSide(cSide);
        gr.FillRectangle(&bSide, 0.0f, 0.0f, float(kSideW), float(kH));
        SolidBrush bDiv(cRule);
        gr.FillRectangle(&bDiv, float(kSideW), 0.0f, 1.0f, float(kH));
    }

    // Sidebar logo
    fill_round(gr, RectF(22, 24, 38, 38), 10, cBadgeBg, Color(120, 239, 68, 68));
    {
        SolidBrush bCr(cCrimson);
        gr.FillRectangle(&bCr, 32.0f, 32.0f, 5.5f, 21.0f);
        gr.FillRectangle(&bCr, 32.0f, 47.5f, 17.0f, 5.5f);
        SolidBrush bRb(cRuby);
        gr.FillEllipse(&bRb, 43.0f, 32.0f, 7.5f, 7.5f);
    }
    gr.DrawString(L"Lenano", -1, &fBrand, PointF(68, 22), &bText);
    gr.DrawString(L"CUDA Setup", -1, &fSmall, PointF(70, 47), &bRuby);

    // Sidebar steps
    const wchar_t * stepNames[5] = {
        L"1. Hardware Check",
        L"2. Install Options",
        L"3. Toolchain & CUDA",
        L"4. Compile & Model",
        L"5. Finish & Launch"
    };
    int curSideStep = (st.page == Page::Welcome) ? 0
                    : (st.page == Page::Options) ? 1
                    : (st.page == Page::Complete) ? 4
                    : (st.active_step <= 1 ? 2 : 3);
    for (int i = 0; i < 5; i++) {
        float sy = 104.0f + i * 44.0f;
        bool done = (i < curSideStep) || (st.page == Page::Complete && st.success);
        bool cur = (i == curSideStep && st.page != Page::Complete);
        if (cur) fill_round(gr, RectF(14, sy - 6, kSideW - 28, 32), 7, cSlate);
        Color dot = done ? cGreen : (cur ? cCrimson : Color(80, 178, 156, 162));
        SolidBrush bDot(dot);
        gr.FillEllipse(&bDot, 26.0f, sy + 6.0f, 8.0f, 8.0f);
        SolidBrush bLbl(cur || done ? cText : cMuted);
        gr.DrawString(stepNames[i], -1, cur ? &fSec : &fBody, PointF(42, sy + 2), &bLbl);
    }

    gr.DrawString(L"Mistral 5 Nano · 95B\nZero UAC · Portable", -1, &fSmall, PointF(22, kH - 52), &bMuted);

    // Main content area
    const float cx = float(kSideW) + 28.0f;
    const float cw = float(kW) - cx - 28.0f;
    float y = 26.0f;

    if (st.page == Page::Welcome) {
        gr.DrawString(L"Welcome to Lenano CUDA", -1, &fH1, PointF(cx, y), &bText);
        y += 32;
        gr.DrawString(L"This wizard installs the complete Lenano CUDA inference engine, offline Strata\ndashboard, and native Windows Tray app — including portable MSVC, Windows SDK,\nCUDA 12.8.1, Git, CMake, Ninja, and Mistral 5 Nano with zero admin prompts.", -1, &fBody, PointF(cx, y), &bMuted);
        y += 66;

        fill_round(gr, RectF(cx, y, cw, 194), 10, cSlate, cRule);
        float hy = y + 14;
        gr.DrawString(L"Detected Hardware & Environment", -1, &fSec, PointF(cx + 14, hy), &bRuby);
        hy += 26;
        auto row = [&](const wchar_t * k, const std::wstring & v, Color col) {
            gr.DrawString(k, -1, &fBody, PointF(cx + 14, hy), &bMuted);
            SolidBrush bv(col);
            gr.DrawString(v.c_str(), -1, &fMono, RectF(cx + 130, hy - 1, cw - 144, 18), &sfRight, &bv);
            hy += 27;
        };
        row(L"NVIDIA GPU", st.hw.gpu_name, st.hw.has_nvidia ? cText : cAmber);
        row(L"VRAM / Arch", st.hw.gpu_vram, st.hw.has_nvidia ? cRuby : cMuted);
        row(L"System RAM", st.hw.ram_info, cText);
        row(L"Disk Space", st.hw.disk_info, cText);
        row(L"Mistral Vibe", st.hw.has_vibe ? L"Installed (auto-connect ready)" : L"Not detected", st.hw.has_vibe ? cGreen : cMuted);

        y += 214;
        fill_round(gr, RectF(cx, y, cw, 74), 10, Color(255, 28, 17, 20), Color(80, 239, 68, 68));
        gr.DrawString(L"3-Tier Memory Engine (VRAM + Pinned DDR RAM + Direct I/O NVMe)", -1, &fSec, PointF(cx + 14, y + 12), &bText);
        gr.DrawString(L"Automatically adapts to RTX 4070 (12 GB), RTX 4070 Ti SUPER (16 GB), or higher.\nIncludes live NVDEC video detection so desktop and video stay smooth.", -1, &fSmall, PointF(cx + 14, y + 34), &bMuted);

        draw_button(gr, RectF(cx + cw - 126, kH - 58, 126, 34), L"Next  >", "next_options", true);
        draw_button(gr, RectF(cx, kH - 58, 96, 34), L"Cancel", "close", false);
    }
    else if (st.page == Page::Options) {
        gr.DrawString(L"Installation Options", -1, &fH1, PointF(cx, y), &bText);
        y += 34;

        gr.DrawString(L"Install Folder (needs ~50 GB free with model, ~6 GB toolchain + build)", -1, &fSec, PointF(cx, y), &bText);
        y += 22;
        // Edit box positioned at (cx, y, cw - 92, 28)
        draw_button(gr, RectF(cx + cw - 84, y, 84, 28), L"Browse...", "browse_dir", false);
        y += 44;

        gr.DrawString(L"Mistral 5 Nano Abliterated Model (95B-A7B)", -1, &fSec, PointF(cx, y), &bText);
        y += 24;
        struct VarOpt { const wchar_t * title; const wchar_t * desc; };
        VarOpt opts[4] = {
            {L"Xylolabs IQ3_XXS (3.41 bpw · 40.6 GB)", L"Recommended — closest to original (KLD 0.096, Top-1 87.8%)"},
            {L"APEX-I-Mini (3.32 bpw · 39.5 GB)",      L"Slightly smaller, strong chat/code/agentic imatrix (KLD 0.133)"},
            {L"Heretic IQ3_XXS (3.26 bpw · 38.8 GB)",  L"Smallest 3-bit GGUF with built-in MTP draft head"},
            {L"Skip model download",                   L"Build engine & Tray only (download or point to GGUF later)"}
        };
        for (int i = 0; i < 4; i++) {
            RectF r(cx, y, cw, 46);
            bool sel = (st.variant_idx == i);
            fill_round(gr, r, 8, sel ? Color(255, 44, 22, 26) : cSlate, sel ? cCrimson : cRule);
            SolidBrush bRing(sel ? cCrimson : cMuted);
            gr.FillEllipse(&bRing, cx + 14.0f, y + 17.0f, 12.0f, 12.0f);
            if (sel) {
                SolidBrush bIn(Color(255, 255, 255, 255));
                gr.FillEllipse(&bIn, cx + 17.5f, y + 20.5f, 5.0f, 5.0f);
            }
            gr.DrawString(opts[i].title, -1, &fSec, PointF(cx + 34, y + 7), &bText);
            gr.DrawString(opts[i].desc, -1, &fSmall, PointF(cx + 34, y + 24), &bMuted);
            g_hits.push_back({r, "var_" + std::to_string(i), true});
            y += 52;
        }

        y += 4;
        draw_checkbox(gr, cx, y, cw, L"Create Desktop & Start Menu shortcuts (Lenano CUDA)", st.opt_shortcuts, "chk_shortcuts");
        y += 24;
        draw_checkbox(gr, cx, y, cw, L"Connect Mistral 5 Nano to Mistral Vibe Desktop/CLI if installed", st.opt_vibe, "chk_vibe");
        y += 24;
        draw_checkbox(gr, cx, y, cw, L"Launch Lenano CUDA System Tray automatically when done", st.opt_launch_tray, "chk_launch");
        y += 28;
        gr.DrawString(L"Remote Debug Monitor URL (optional, e.g. http://<host>:8090/api/report)", -1, &fSmall, PointF(cx, y), &bMuted);

        draw_button(gr, RectF(cx, kH - 58, 96, 34), L"<  Back", "back_welcome", false);
        draw_button(gr, RectF(cx + cw - 150, kH - 58, 150, 34), L"Install Lenano CUDA", "start_install", true);
    }
    else if (st.page == Page::Installing) {
        gr.DrawString(L"Installing Lenano CUDA...", -1, &fH1, PointF(cx, y), &bText);
        y += 32;

        gr.DrawString(st.stage_title.c_str(), -1, &fSec, PointF(cx, y), &bRuby);
        std::wstring pct = std::to_wstring(int(std::round(st.progress * 100.0))) + L"%";
        gr.DrawString(pct.c_str(), -1, &fMono, RectF(cx, y, cw, 16), &sfRight, &bText);
        y += 24;

        // Main smooth Crimson progress bar
        fill_round(gr, RectF(cx, y, cw, 12), 6, cSlate, cRule);
        if (st.progress > 0.005) {
            float fw = std::max(12.0f, float(cw * st.progress));
            fill_round(gr, RectF(cx, y, fw, 12), 6, cCrimson);
        }
        y += 18;
        gr.DrawString(st.stage_detail.c_str(), -1, &fMono, RectF(cx, y, cw, 18), &sfLeft, &bMuted);
        y += 26;

        // Live log box sits below (positioned via WM_SIZE/update_child_controls)
        if (!st.error_summary.empty()) {
            gr.DrawString(st.error_summary.c_str(), -1, &fSec, PointF(cx, kH - 84), &bAmber);
        }

        if (!st.finished) {
            draw_button(gr, RectF(cx, kH - 58, 120, 34), st.copied_log ? L"Copied!" : L"Copy Full Log", "copy_log", false);
            draw_button(gr, RectF(cx + cw - 110, kH - 58, 110, 34), L"Cancel", "cancel_install", false);
        } else {
            draw_button(gr, RectF(cx, kH - 58, 100, 34), L"<  Options", "back_options", false);
            draw_button(gr, RectF(cx + 108, kH - 58, 116, 34), st.copied_log ? L"Copied!" : L"Copy Full Log", "copy_log", false);
            draw_button(gr, RectF(cx + cw - 224, kH - 58, 116, 34), L"Retry Install", "retry_install", true);
            draw_button(gr, RectF(cx + cw - 100, kH - 58, 100, 34), L"Close", "close", false);
        }
    }
    else if (st.page == Page::Complete) {
        gr.DrawString(L"Lenano CUDA is Ready!", -1, &fH1, PointF(cx, y), &bGreen);
        y += 32;
        gr.DrawString(L"All components have been installed, compiled for your NVIDIA GPU, and configured.", -1, &fBody, PointF(cx, y), &bMuted);
        y += 34;

        fill_round(gr, RectF(cx, y, cw, 224), 10, cSlate, cRule);
        float ry = y + 16;
        auto row = [&](const wchar_t * k, const std::wstring & v, Color col) {
            gr.DrawString(k, -1, &fBody, PointF(cx + 14, ry), &bMuted);
            SolidBrush bv(col);
            gr.DrawString(v.c_str(), -1, &fMono, RectF(cx + 140, ry - 1, cw - 154, 18), &sfRight, &bv);
            ry += 30;
        };
        row(L"Install Folder", st.install_dir, cText);
        row(L"GPU Target", st.hw.gpu_name + L" (SM " + st.hw.cuda_sm + L")", cRuby);
        row(L"Tray App", L"build\\bin\\lenano-tray.exe", cText);
        row(L"Monitor UI", L"http://127.0.0.1:8080/monitor", cRuby);
        row(L"OpenAI API", L"http://127.0.0.1:8080/v1", cText);
        row(L"Mistral Vibe", st.vibe_status, st.vibe_status.find(L"Connected") != std::wstring::npos ? cGreen : cMuted);

        draw_button(gr, RectF(cx, kH - 58, 130, 34), L"Open Folder", "open_folder", false);
        draw_button(gr, RectF(cx + cw - 270, kH - 58, 154, 34), L"Launch Tray App", "launch_tray", true);
        draw_button(gr, RectF(cx + cw - 106, kH - 58, 106, 34), L"Finish", "close", false);
    }

    Graphics screen(hdc);
    screen.DrawImage(&back, 0, 0);
    EndPaint(hwnd, &ps);
}

void browse_folder(HWND hwnd) {
    BROWSEINFOW bi{};
    bi.hwndOwner = hwnd;
    bi.lpszTitle = L"Select installation folder for Lenano CUDA";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (pidl) {
        wchar_t path[MAX_PATH]{};
        if (SHGetPathFromIDListW(pidl, path)) {
            std::lock_guard lk(g.mu);
            g.install_dir = path;
            SetWindowTextW(g_edit_dir, path);
        }
        CoTaskMemFree(pidl);
    }
}

void launch_tray_app() {
    std::wstring dir;
    { std::lock_guard lk(g.mu); dir = g.install_dir; }
    fs::path tray = fs::path(dir) / L"build" / L"bin" / L"lenano-tray.exe";
    if (!fs::exists(tray)) tray = fs::path(dir) / L"build" / L"bin" / L"Release" / L"lenano-tray.exe";
    if (fs::exists(tray)) {
        ShellExecuteW(nullptr, L"open", tray.c_str(), nullptr, dir.c_str(), SW_SHOWNORMAL);
    }
}

void trigger_install_start(bool from_controls) {
    if (from_controls) {
        wchar_t buf[MAX_PATH]{}, rbuf[512]{};
        GetWindowTextW(g_edit_dir, buf, MAX_PATH);
        GetWindowTextW(g_edit_report, rbuf, 512);
        std::lock_guard lk(g.mu);
        if (wcslen(buf) > 0) g.install_dir = buf;
        g.report_url = rbuf;
    }
    {
        std::lock_guard lk(g.mu);
        g.page = Page::Installing;
        g.installing = true;
        g.finished = false;
        g.success = false;
        g.cancelled = false;
        g.error_summary.clear();
        g.progress = 0.02;
    }
    SetWindowTextW(g_edit_log, L"");
    update_child_controls();
    g_cancel = false;
    g_remote_busy = false;
    if (g_worker.joinable()) g_worker.join();
    g_worker = std::thread(run_installation_worker);
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

void handle_click(const std::string & id) {
    if (id == "close") {
        DestroyWindow(g_hwnd);
    } else if (id == "next_options") {
        { std::lock_guard lk(g.mu); g.page = Page::Options; }
        update_child_controls();
    } else if (id == "back_welcome") {
        { std::lock_guard lk(g.mu); g.page = Page::Welcome; }
        update_child_controls();
    } else if (id == "back_options") {
        { std::lock_guard lk(g.mu); g.page = Page::Options; g.error_summary.clear(); g.finished = false; }
        update_child_controls();
    } else if (id == "browse_dir") {
        browse_folder(g_hwnd);
    } else if (id.rfind("var_", 0) == 0) {
        std::lock_guard lk(g.mu);
        g.variant_idx = std::stoi(id.substr(4));
    } else if (id == "chk_shortcuts") {
        std::lock_guard lk(g.mu); g.opt_shortcuts = !g.opt_shortcuts;
    } else if (id == "chk_vibe") {
        std::lock_guard lk(g.mu); g.opt_vibe = !g.opt_vibe;
    } else if (id == "chk_launch") {
        std::lock_guard lk(g.mu); g.opt_launch_tray = !g.opt_launch_tray;
    } else if (id == "start_install") {
        trigger_install_start(true);
    } else if (id == "retry_install") {
        trigger_install_start(false);
    } else if (id == "copy_log") {
        std::wstring full;
        { std::lock_guard lk(g.mu); full = widen(g.full_log_utf8); g.copied_log = true; }
        if (OpenClipboard(g_hwnd)) {
            EmptyClipboard();
            size_t bytes = (full.size() + 1) * sizeof(wchar_t);
            HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
            if (hMem) { memcpy(GlobalLock(hMem), full.c_str(), bytes); GlobalUnlock(hMem); SetClipboardData(CF_UNICODETEXT, hMem); }
            CloseClipboard();
        }
        std::thread([] {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            { std::lock_guard lk(g.mu); g.copied_log = false; }
            if (g_hwnd) PostMessageW(g_hwnd, WM_WIZ_UPDATE, 0, 0);
        }).detach();
    } else if (id == "cancel_install") {
        g_cancel = true;
        post_log(L"[Setup] Cancelling installation...");
    } else if (id == "open_folder") {
        std::wstring dir;
        { std::lock_guard lk(g.mu); dir = g.install_dir; }
        ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (id == "launch_tray") {
        launch_tray_app();
    }
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT:
        paint_wizard(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        HDC hdc = reinterpret_cast<HDC>(wp);
        HWND ctl = reinterpret_cast<HWND>(lp);
        if (ctl == g_edit_log) {
            SetTextColor(hdc, rgbLogFg);
            SetBkColor(hdc, rgbLogBg);
            return reinterpret_cast<LRESULT>(g_br_log);
        }
        SetTextColor(hdc, rgbText);
        SetBkColor(hdc, rgbSlate);
        return reinterpret_cast<LRESULT>(g_br_slate);
    }
    case WM_WIZ_UPDATE:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_WIZ_LOG: {
        auto * line = reinterpret_cast<std::wstring *>(lp);
        if (line) {
            int len = GetWindowTextLengthW(g_edit_log);
            std::wstring append = *line + L"\r\n";
            SendMessageW(g_edit_log, EM_SETSEL, len, len);
            SendMessageW(g_edit_log, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(append.c_str()));
            delete line;
        }
        return 0;
    }
    case WM_WIZ_DONE: {
        update_child_controls();
        InvalidateRect(hwnd, nullptr, FALSE);
        bool autoLaunch = false;
        { std::lock_guard lk(g.mu); autoLaunch = g.success && g.opt_launch_tray; }
        if (autoLaunch) launch_tray_app();
        return 0;
    }
    case WM_WIZ_REMOTE: {
        if (wp == 1) {
            // Remote retry command: cancel current run if any, sync latest GitHub scripts, and re-run!
            bool wasRunning = false;
            { std::lock_guard lk(g.mu); wasRunning = g.installing; }
            if (wasRunning) g_cancel = true;
            std::thread([] {
                if (g_worker.joinable()) g_worker.join();
                PostMessageW(g_hwnd, WM_WIZ_REMOTE, 3, 0);
            }).detach();
        } else if (wp == 3) {
            trigger_install_start(false);
        } else if (wp == 2) {
            // Remote self-update command: download latest LenanoCUDA-Setup.exe and relaunch with --auto-start!
            g_cancel = true;
            std::wstring uurl;
            { std::lock_guard lk(g.mu); uurl = g_pending_update_url; g.page = Page::Installing; }
            update_child_controls();
            std::thread([uurl] {
                if (g_worker.joinable()) g_worker.join();
                perform_self_update_and_relaunch(uurl);
            }).detach();
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        float mx = GET_X_LPARAM(lp) / g_dpi;
        float my = GET_Y_LPARAM(lp) / g_dpi;
        std::string nh;
        for (const auto & h : g_hits) {
            if (h.enabled && h.rect.Contains(mx, my)) { nh = h.id; break; }
        }
        if (nh != g_hover) {
            g_hover = nh;
            SetCursor(LoadCursorW(nullptr, nh.empty() ? IDC_ARROW : IDC_HAND));
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        float mx = GET_X_LPARAM(lp) / g_dpi;
        float my = GET_Y_LPARAM(lp) / g_dpi;
        for (const auto & h : g_hits) {
            if (h.enabled && h.rect.Contains(mx, my)) {
                handle_click(h.id);
                break;
            }
        }
        return 0;
    }
    case WM_DESTROY:
        g_cancel = true;
        g_app_alive = false;
        if (g_worker.joinable()) g_worker.join();
        if (g_reporter.joinable()) g_reporter.join();
        if (g_job) CloseHandle(g_job);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // Job object ensures any child installer/compiler processes exit cleanly if wizard closes
    g_job = CreateJobObjectW(nullptr, nullptr);
    if (g_job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    }

    GdiplusStartupInput gsi;
    ULONG_PTR gdip = 0;
    GdiplusStartup(&gdip, &gsi, nullptr);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"LenanoCudaSetupClass";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);

    HDC dc = GetDC(nullptr);
    g_dpi = float(GetDeviceCaps(dc, LOGPIXELSX)) / 96.0f;
    ReleaseDC(nullptr, dc);

    int winW = int(std::round(kW * g_dpi));
    int winH = int(std::round(kH * g_dpi));
    RECT wr{0, 0, winW, winH};
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRectExForDpi(&wr, style, FALSE, 0, UINT(std::round(96.0f * g_dpi)));
    int fullW = wr.right - wr.left;
    int fullH = wr.bottom - wr.top;
    int sx = (GetSystemMetrics(SM_CXSCREEN) - fullW) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - fullH) / 2;

    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"Lenano CUDA — Setup Wizard",
                             style, sx, sy, fullW, fullH, nullptr, nullptr, hInst, nullptr);

    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    DWORD corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(g_hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    g_br_slate = CreateSolidBrush(rgbSlate);
    g_br_log   = CreateSolidBrush(rgbLogBg);
    g_font_ui   = CreateFontW(-int(13 * g_dpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_font_mono = CreateFontW(-int(12 * g_dpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");

    auto sc = [&](int v) { return int(std::round(v * g_dpi)); };
    const int cx = kSideW + 28;
    const int cw = kW - cx - 28;

    // Capture hostname & optional CLI flags (--report-url, --dir, --variant, --auto-start)
    wchar_t comp[128]{}; DWORD csz = 128;
    if (GetComputerNameW(comp, &csz)) g.host_name = comp;
    else g.host_name = L"windows-pc";
    if (wchar_t * envUrl = _wgetenv(L"LENANO_REPORT_URL")) g.report_url = envUrl;
    int argc = 0;
    LPWSTR * argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; i++) {
        if (wcscmp(argv[i], L"--report-url") == 0 && i + 1 < argc) g.report_url = argv[++i];
        else if (wcscmp(argv[i], L"--dir") == 0 && i + 1 < argc) g.install_dir = argv[++i];
        else if (wcscmp(argv[i], L"--variant") == 0 && i + 1 < argc) g.variant_idx = std::clamp(_wtoi(argv[++i]), 0, 3);
        else if (wcscmp(argv[i], L"--auto-start") == 0) g.auto_start = true;
        else if (wcscmp(argv[i], L"--no-shortcuts") == 0) g.opt_shortcuts = false;
        else if (wcscmp(argv[i], L"--no-vibe") == 0) g.opt_vibe = false;
        else if (wcscmp(argv[i], L"--no-launch") == 0) g.opt_launch_tray = false;
    }
    if (argv) LocalFree(argv);

    g_edit_dir = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                 WS_CHILD | ES_AUTOHSCROLL,
                                 sc(cx), sc(82), sc(cw - 92), sc(28),
                                 g_hwnd, reinterpret_cast<HMENU>(INT_PTR(ID_EDIT_DIR)), hInst, nullptr);
    SendMessageW(g_edit_dir, WM_SETFONT, reinterpret_cast<WPARAM>(g_font_ui), TRUE);

    g_edit_report = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                    WS_CHILD | ES_AUTOHSCROLL,
                                    sc(cx), sc(456), sc(cw), sc(26),
                                    g_hwnd, reinterpret_cast<HMENU>(INT_PTR(ID_EDIT_REPORT)), hInst, nullptr);
    SendMessageW(g_edit_report, WM_SETFONT, reinterpret_cast<WPARAM>(g_font_ui), TRUE);

    g_edit_log = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                 WS_CHILD | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                                 sc(cx), sc(130), sc(cw), sc(kH - 224),
                                 g_hwnd, reinterpret_cast<HMENU>(INT_PTR(ID_EDIT_LOG)), hInst, nullptr);
    SendMessageW(g_edit_log, WM_SETFONT, reinterpret_cast<WPARAM>(g_font_mono), TRUE);
    SendMessageW(g_edit_log, EM_SETLIMITTEXT, 0, 0);

    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    // Persistent remote monitor & command loop (runs whenever report_url is set, even after failure)
    g_reporter = std::thread([] {
        while (g_app_alive.load()) {
            bool busy = false;
            { std::lock_guard lk(g.mu); busy = g.installing; }
            std::this_thread::sleep_for(std::chrono::milliseconds(busy ? 500 : 2200));
            if (!g_app_alive.load()) break;
            flush_remote_report(false);
        }
    });

    std::thread([] {
        probe_system();
        bool doAuto = false;
        { std::lock_guard lk(g.mu); doAuto = g.auto_start; }
        if (doAuto && g_hwnd) {
            PostMessageW(g_hwnd, WM_WIZ_REMOTE, 3, 0);
        }
    }).detach();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_br_slate) DeleteObject(g_br_slate);
    if (g_br_log) DeleteObject(g_br_log);
    if (g_font_ui) DeleteObject(g_font_ui);
    if (g_font_mono) DeleteObject(g_font_mono);
    GdiplusShutdown(gdip);
    CoUninitialize();
    return 0;
}
