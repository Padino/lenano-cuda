#!/usr/bin/env python3
"""
Lenano End-to-End Qualification & Benchmark Suite

Tests a running `lenano-server` against all Lenano hardware, memory, throughput,
coexistence, quality, Lazy Vision, dashboard, and OpenAI API requirements, and
emits structured JSON + Markdown qualification reports.

Zero external Python dependencies (Python 3.10+ stdlib only).
"""

from __future__ import annotations

import argparse
import base64
import datetime
import json
import os
import re
import statistics
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
import zlib
from pathlib import Path
from typing import Any

GIB = 1024 ** 3
MIB = 1024 ** 2
HARD_BUDGET_BYTES = 14 * GIB  # 14.0 GiB hard ceiling (15,032,385,536 B)


class HttpClient:
    def __init__(self, base_url: str, api_key: str | None = None, timeout: float = 180.0):
        self.base_url = base_url.rstrip("/")
        self.api_key = api_key
        self.timeout = timeout

    def _headers(self, extra: dict[str, str] | None = None) -> dict[str, str]:
        h = {"Accept": "application/json"}
        if self.api_key:
            h["Authorization"] = f"Bearer {self.api_key}"
        if extra:
            h.update(extra)
        return h

    def get_raw(self, path: str, timeout: float | None = None) -> tuple[int, str, dict[str, str]]:
        req = urllib.request.Request(
            self.base_url + path,
            headers=self._headers({"Accept": "*/*"}),
            method="GET",
        )
        try:
            with urllib.request.urlopen(req, timeout=timeout or self.timeout) as resp:
                body = resp.read().decode("utf-8", errors="replace")
                return resp.status, body, dict(resp.headers.items())
        except urllib.error.HTTPError as e:
            body = e.read().decode("utf-8", errors="replace") if e.fp else ""
            return e.code, body, dict(e.headers.items()) if e.headers else {}

    def get_json(self, path: str, timeout: float | None = None) -> tuple[int, Any]:
        code, body, _ = self.get_raw(path, timeout=timeout)
        try:
            return code, json.loads(body)
        except json.JSONDecodeError:
            return code, {"_raw": body[:500]}

    def post_json(self, path: str, payload: dict[str, Any], timeout: float | None = None) -> tuple[int, Any]:
        data = json.dumps(payload).encode("utf-8")
        req = urllib.request.Request(
            self.base_url + path,
            data=data,
            headers=self._headers({"Content-Type": "application/json"}),
            method="POST",
        )
        try:
            with urllib.request.urlopen(req, timeout=timeout or self.timeout) as resp:
                body = resp.read().decode("utf-8", errors="replace")
                try:
                    return resp.status, json.loads(body)
                except json.JSONDecodeError:
                    return resp.status, {"_raw": body[:500]}
        except urllib.error.HTTPError as e:
            body = e.read().decode("utf-8", errors="replace") if e.fp else ""
            try:
                return e.code, json.loads(body)
            except json.JSONDecodeError:
                return e.code, {"_raw": body[:500]}

    def post_sse_chat(
        self,
        payload: dict[str, Any],
        timeout: float | None = None,
        stop_event: threading.Event | None = None,
    ) -> dict[str, Any]:
        payload = dict(payload)
        payload["stream"] = True
        payload.setdefault("stream_options", {"include_usage": True})
        data = json.dumps(payload).encode("utf-8")
        req = urllib.request.Request(
            self.base_url + "/v1/chat/completions",
            data=data,
            headers=self._headers({"Content-Type": "application/json", "Accept": "text/event-stream"}),
            method="POST",
        )

        t0 = time.perf_counter()
        t_first: float | None = None
        content_parts: list[str] = []
        reasoning_parts: list[str] = []
        chunk_tokens = 0
        usage: dict[str, Any] | None = None
        timings: dict[str, Any] | None = None
        tool_calls: list[Any] = []
        status = 0

        try:
            with urllib.request.urlopen(req, timeout=timeout or self.timeout) as resp:
                status = resp.status
                for raw_line in resp:
                    if stop_event and stop_event.is_set():
                        break
                    line = raw_line.decode("utf-8", errors="replace").strip()
                    if not line.startswith("data:"):
                        continue
                    data_str = line[5:].strip()
                    if not data_str or data_str == "[DONE]":
                        break
                    try:
                        obj = json.loads(data_str)
                    except json.JSONDecodeError:
                        continue
                    if isinstance(obj.get("usage"), dict):
                        usage = obj["usage"]
                    if isinstance(obj.get("timings"), dict):
                        timings = obj["timings"]
                    choices = obj.get("choices") or []
                    if choices:
                        delta = choices[0].get("delta") or {}
                        rc = delta.get("reasoning_content")
                        if isinstance(rc, str) and rc:
                            if t_first is None:
                                t_first = time.perf_counter()
                            reasoning_parts.append(rc)
                            chunk_tokens += 1
                        ct = delta.get("content")
                        if isinstance(ct, str) and ct:
                            if t_first is None:
                                t_first = time.perf_counter()
                            content_parts.append(ct)
                            chunk_tokens += 1
                        if delta.get("tool_calls"):
                            if t_first is None:
                                t_first = time.perf_counter()
                            tool_calls.extend(delta["tool_calls"])
        except urllib.error.HTTPError as e:
            status = e.code
            err_body = e.read().decode("utf-8", errors="replace") if e.fp else ""
            return {"ok": False, "status": status, "error": err_body[:400]}
        except Exception as e:
            return {"ok": False, "status": status, "error": str(e)}

        t_end = time.perf_counter()
        elapsed_s = max(1e-6, t_end - t0)
        ttft_ms = (t_first - t0) * 1000.0 if t_first is not None else elapsed_s * 1000.0
        decode_s = max(1e-6, t_end - t_first) if t_first is not None else elapsed_s

        prompt_tokens = (usage or {}).get("prompt_tokens")
        completion_tokens = (usage or {}).get("completion_tokens") or chunk_tokens

        decode_tok_s = None
        if timings and isinstance(timings.get("predicted_per_second"), (int, float)):
            decode_tok_s = float(timings["predicted_per_second"])
        elif completion_tokens > 1 and decode_s > 0:
            decode_tok_s = (completion_tokens - 1) / decode_s
        elif completion_tokens == 1:
            decode_tok_s = 1.0 / decode_s

        prefill_tok_s = None
        if timings and isinstance(timings.get("prompt_per_second"), (int, float)):
            prefill_tok_s = float(timings["prompt_per_second"])
        elif prompt_tokens and ttft_ms > 0:
            prefill_tok_s = float(prompt_tokens) / (ttft_ms / 1000.0)

        return {
            "ok": status == 200,
            "status": status,
            "ttft_ms": round(ttft_ms, 2),
            "elapsed_s": round(elapsed_s, 3),
            "prompt_tokens": prompt_tokens,
            "completion_tokens": completion_tokens,
            "prefill_tok_s": round(prefill_tok_s, 2) if prefill_tok_s is not None else None,
            "decode_tok_s": round(decode_tok_s, 2) if decode_tok_s is not None else None,
            "content": "".join(content_parts),
            "reasoning": "".join(reasoning_parts),
            "tool_calls": tool_calls,
            "usage": usage,
            "timings": timings,
        }


def make_synthetic_prompt(target_tokens: int, seed_tag: str) -> str:
    """Create a deterministic technical passage sized roughly to target_tokens."""
    header = (
        f"[Lenano Prefill Benchmark Run: {seed_tag}, Target ~{target_tokens} tokens]\n"
        "Summarize the primary bottleneck mentioned in the following engineering notes "
        "in one single short sentence.\n\n"
    )
    paragraph_tpl = (
        "Section {idx:04d} ({tag}): On Apple M5 Pro unified memory systems with 24 GiB RAM, "
        "streaming MXFP4 routed Mixture-of-Experts weights directly from internal NVMe via "
        "pread with F_NOCACHE enabled avoids macOS Unified Buffer Cache bloat while saturating "
        "up to 13.7 GB/s across eight worker threads. Overlapping router dispatch with grouped "
        "delta-product recurrence and deep sparse attention preserves interactive latency.\n"
    )
    # ~68 tokens per paragraph; compute exact count
    est_paras = max(1, (target_tokens - 32) // 68)
    parts = [header]
    for i in range(est_paras):
        parts.append(paragraph_tpl.format(idx=i, tag=seed_tag))
    parts.append("\nProvide a one-sentence summary now.")
    return "".join(parts)


def make_test_png_data_url(width: int = 128, height: int = 128) -> str:
    """Generate a valid solid-red left / solid-blue right PNG in pure Python stdlib."""
    raw_rows = bytearray()
    for _y in range(height):
        raw_rows.append(0)  # filter type None
        for x in range(width):
            if x < width // 2:
                raw_rows.extend((220, 30, 30))   # Red
            else:
                raw_rows.extend((30, 80, 220))   # Blue

    def png_chunk(chunk_type: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(chunk_type + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + chunk_type + data + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    idat = zlib.compress(bytes(raw_rows), level=6)
    png_bytes = (
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", ihdr)
        + png_chunk(b"IDAT", idat)
        + png_chunk(b"IEND", b"")
    )
    return "data:image/png;base64," + base64.b64encode(png_bytes).decode("ascii")


def query_macos_memory_health() -> dict[str, Any]:
    out: dict[str, Any] = {}
    try:
        swap_s = subprocess.check_output(["sysctl", "-n", "vm.swapusage"], text=True, timeout=5).strip()
        out["vm_swapusage_raw"] = swap_s
        m = re.search(r"used\s*=\s*([0-9.]+)([KMG])", swap_s)
        if m:
            val = float(m.group(1))
            mult = {"K": 1024, "M": MIB, "G": GIB}[m.group(2)]
            out["swap_used_bytes"] = int(val * mult)
    except Exception as e:
        out["swap_error"] = str(e)
    try:
        lvl = int(subprocess.check_output(
            ["sysctl", "-n", "kern.memorystatus_vm_pressure_level"], text=True, timeout=5
        ).strip())
        out["memory_pressure_level"] = lvl
        out["memory_pressure_label"] = "normal" if lvl <= 1 else ("warn" if lvl == 2 else "critical")
    except Exception as e:
        out["pressure_error"] = str(e)
    return out


# ---------------- Benchmark Suites ----------------

def run_contract_checks(client: HttpClient, forced_model: str | None) -> tuple[dict[str, Any], str]:
    res: dict[str, Any] = {"checks": {}}

    # 1. Dashboard routes
    for path in ("/", "/monitor"):
        code, body, _ = client.get_raw(path, timeout=15)
        has_lenano = "Lenano" in body
        has_ext_url = bool(re.search(r"https?://", body))
        res["checks"][f"GET {path}"] = {
            "pass": code == 200 and has_lenano and not has_ext_url,
            "status": code,
            "bytes": len(body),
            "offline_clean": not has_ext_url,
        }

    # 2. /health
    h_code, h_json = client.get_json("/health", timeout=10)
    h_ok = (
        h_code == 200
        and isinstance(h_json, dict)
        and all(k in h_json for k in ("ok", "engine_state", "memory", "gpu"))
    )
    res["checks"]["GET /health"] = {"pass": h_ok, "status": h_code, "snapshot": h_json}

    # 3. /telemetry
    t_code, t_json = client.get_json("/telemetry", timeout=10)
    req_sections = (
        "schema_version", "instance", "model", "rates", "moe_cache",
        "nvme_stream", "mtp", "kv_cache", "memory_budget", "gpu_governor",
        "vision", "work", "activity",
    )
    missing = [k for k in req_sections if not (isinstance(t_json, dict) and k in t_json)]
    res["checks"]["GET /telemetry"] = {
        "pass": t_code == 200 and not missing,
        "status": t_code,
        "missing_keys": missing,
        "schema_version": t_json.get("schema_version") if isinstance(t_json, dict) else None,
    }

    # 4. /v1/models
    m_code, m_json = client.get_json("/v1/models", timeout=10)
    models_data = m_json.get("data", []) if isinstance(m_json, dict) else []
    detected_model = forced_model
    if not detected_model and models_data and isinstance(models_data[0], dict):
        detected_model = models_data[0].get("id")
    if not detected_model and isinstance(t_json, dict):
        detected_model = (t_json.get("model") or {}).get("id")
    detected_model = detected_model or "nemochonk-nano-95b-mxfp4"
    res["checks"]["GET /v1/models"] = {
        "pass": m_code == 200 and len(models_data) >= 1,
        "status": m_code,
        "model_id": detected_model,
    }

    # 5. POST /v1/governor round-trip
    g1_code, g1_json = client.post_json("/v1/governor", {"mode": "strict"}, timeout=10)
    g2_code, g2_json = client.post_json("/v1/governor", {"mode": "auto"}, timeout=10)
    res["checks"]["POST /v1/governor"] = {
        "pass": g1_code == 200 and g2_code == 200,
        "strict_status": g1_code,
        "auto_status": g2_code,
        "strict_resp": g1_json,
        "auto_resp": g2_json,
    }

    # 6. POST /v1/chat/completions (non-streaming quick check)
    c_code, c_json = client.post_json(
        "/v1/chat/completions",
        {
            "model": detected_model,
            "messages": [{"role": "user", "content": "Reply with the single word OK."}],
            "max_tokens": 12,
            "temperature": 0.0,
            "stream": False,
        },
        timeout=90,
    )
    c_ok = (
        c_code == 200
        and isinstance(c_json, dict)
        and bool(c_json.get("choices"))
    )
    res["checks"]["POST /v1/chat/completions"] = {"pass": c_ok, "status": c_code}

    # 7. POST /v1/responses
    r_code, r_json = client.post_json(
        "/v1/responses",
        {
            "model": detected_model,
            "input": "Reply with the single word OK.",
            "max_output_tokens": 12,
        },
        timeout=90,
    )
    r_ok = r_code == 200 and isinstance(r_json, dict) and ("id" in r_json or "output" in r_json)
    res["checks"]["POST /v1/responses"] = {"pass": r_ok, "status": r_code}

    res["pass"] = all(v["pass"] for v in res["checks"].values())
    return res, detected_model


def run_prefill_suite(client: HttpClient, model_id: str, lengths: list[int]) -> dict[str, Any]:
    runs: list[dict[str, Any]] = []
    # Short prompt + requested long prompts
    targets = [64] + lengths
    for idx, tok_len in enumerate(targets):
        tag = f"pf-{int(time.time())}-{idx}-{tok_len}"
        prompt = (
            f"({tag}) Name the capital of France in one word."
            if tok_len <= 64
            else make_synthetic_prompt(tok_len, tag)
        )
        r = client.post_sse_chat(
            {
                "model": model_id,
                "messages": [{"role": "user", "content": prompt}],
                "max_tokens": 16,
                "temperature": 0.0,
            },
            timeout=300,
        )
        runs.append({
            "target_tokens": tok_len,
            "ok": r.get("ok", False),
            "prompt_tokens": r.get("prompt_tokens"),
            "ttft_ms": r.get("ttft_ms"),
            "prefill_tok_s": r.get("prefill_tok_s"),
            "error": r.get("error"),
        })
    return {
        "pass": all(x["ok"] for x in runs),
        "runs": runs,
    }


def run_decode_suite(client: HttpClient, model_id: str, max_tokens: int) -> dict[str, Any]:
    prompts = [
        (
            "cold",
            f"[cold-{int(time.time())}] Write a detailed step-by-step explanation of lock-free "
            "ring buffers, memory ordering (acquire/release), and false sharing prevention in C++20."
        ),
        (
            "warm",
            "Continue by writing a complete C++20 single-producer single-consumer ring buffer "
            "implementation with cache-line padding and explaining each atomic load and store."
        ),
    ]
    runs: list[dict[str, Any]] = []
    for label, prompt in prompts:
        _, t_before = client.get_json("/telemetry", timeout=10)
        nvme_before = ((t_before.get("nvme_stream") or {}).get("bytes_read_total")) if isinstance(t_before, dict) else None

        r = client.post_sse_chat(
            {
                "model": model_id,
                "messages": [{"role": "user", "content": prompt}],
                "max_tokens": max_tokens,
                "temperature": 0.2,
            },
            timeout=240,
        )

        _, t_after = client.get_json("/telemetry", timeout=10)
        t_after = t_after if isinstance(t_after, dict) else {}
        nvme_after = (t_after.get("nvme_stream") or {}).get("bytes_read_total")
        nvme_delta = (
            max(0, nvme_after - nvme_before)
            if isinstance(nvme_before, (int, float)) and isinstance(nvme_after, (int, float))
            else None
        )

        runs.append({
            "phase": label,
            "ok": r.get("ok", False),
            "completion_tokens": r.get("completion_tokens"),
            "ttft_ms": r.get("ttft_ms"),
            "decode_tok_s": r.get("decode_tok_s"),
            "raw_step_s": (t_after.get("rates") or {}).get("raw_step_s"),
            "mtp_acceptance_rate": (t_after.get("mtp") or {}).get("acceptance_rate"),
            "mtp_mean_tok_per_step": (t_after.get("mtp") or {}).get("mean_tokens_per_step"),
            "mtp_io_amortization_x": (t_after.get("mtp") or {}).get("io_amortization_x"),
            "hot_cache_hit_window": (t_after.get("moe_cache") or {}).get("hit_rate_window"),
            "nvme_live_gbs": (t_after.get("nvme_stream") or {}).get("live_gbs"),
            "nvme_batch_p50_ms": (t_after.get("nvme_stream") or {}).get("batch_lat_p50_ms"),
            "nvme_bytes_streamed": nvme_delta,
            "error": r.get("error"),
        })

    return {
        "pass": all(x["ok"] for x in runs),
        "runs": runs,
    }


def run_memory_audit(client: HttpClient) -> dict[str, Any]:
    _, tel = client.get_json("/telemetry", timeout=10)
    tel = tel if isinstance(tel, dict) else {}
    mem = tel.get("memory_budget") or {}
    kv = tel.get("kv_cache") or {}
    nvme = tel.get("nvme_stream") or {}
    sys_mem = query_macos_memory_health()

    fp = mem.get("phys_footprint_bytes")
    peak = mem.get("peak_phys_footprint_bytes")
    hard_limit = mem.get("hard_limit_bytes") or HARD_BUDGET_BYTES
    swap_delta = mem.get("swap_delta_bytes")
    pressure = mem.get("memory_pressure")
    ubc_bloat = nvme.get("ubc_bloat_bytes")
    kv_cap = kv.get("capacity_tokens")

    checks = {
        "context_256k_ready": isinstance(kv_cap, int) and kv_cap >= 262144,
        "phys_footprint_within_14gib": isinstance(fp, (int, float)) and fp <= hard_limit,
        "peak_within_14gib": isinstance(peak, (int, float)) and peak <= hard_limit,
        "zero_swap_delta": swap_delta == 0,
        "normal_memory_pressure": pressure == "normal",
        "zero_ubc_bloat": ubc_bloat == 0,
        "f_nocache_enforced": nvme.get("f_nocache_enforced") is True,
    }

    return {
        "pass": all(checks.values()),
        "checks": checks,
        "metrics": {
            "kv_capacity_tokens": kv_cap,
            "phys_footprint_gib": round(fp / GIB, 3) if isinstance(fp, (int, float)) else None,
            "peak_phys_footprint_gib": round(peak / GIB, 3) if isinstance(peak, (int, float)) else None,
            "rss_gib": round(mem["rss_bytes"] / GIB, 3) if isinstance(mem.get("rss_bytes"), (int, float)) else None,
            "hard_limit_gib": round(hard_limit / GIB, 3),
            "swap_delta_bytes": swap_delta,
            "host_external_cache_delta_bytes": mem.get("host_external_cache_delta_bytes"),
            "ubc_bloat_bytes": ubc_bloat,
            "memory_pressure": pressure,
            "breakdown_bytes": mem.get("breakdown_bytes"),
            "host_sysctl": sys_mem,
        },
    }


def run_coexistence_suite(
    client: HttpClient,
    model_id: str,
    coex_bin: Path,
    seconds: int,
) -> dict[str, Any]:
    if not coex_bin.exists():
        return {"pass": False, "error": f"Coexistence binary not found: {coex_bin}"}

    results: dict[str, Any] = {}
    for mode in ("auto", "strict"):
        g_code, _ = client.post_json("/v1/governor", {"mode": mode}, timeout=10)
        time.sleep(0.3)

        stop_ev = threading.Event()
        decode_rates: list[float] = []
        decode_errors: list[str] = []

        def decode_worker() -> None:
            turn = 0
            while not stop_ev.is_set():
                turn += 1
                r = client.post_sse_chat(
                    {
                        "model": model_id,
                        "messages": [
                            {
                                "role": "user",
                                "content": (
                                    f"[coex-{mode}-{turn}] Write a thorough technical essay on "
                                    "Apple Silicon unified memory architecture, GPU command buffer "
                                    "scheduling, and display frame pacing."
                                ),
                            }
                        ],
                        "max_tokens": 512,
                        "temperature": 0.4,
                    },
                    timeout=180,
                    stop_event=stop_ev,
                )
                if r.get("ok") and isinstance(r.get("decode_tok_s"), (int, float)):
                    decode_rates.append(float(r["decode_tok_s"]))
                elif not stop_ev.is_set() and r.get("error"):
                    decode_errors.append(str(r["error"]))

        t = threading.Thread(target=decode_worker, daemon=True)
        t.start()
        # Allow decode to ramp up before measuring video playback
        time.sleep(1.5)

        with tempfile.NamedTemporaryFile(suffix=".json", delete=False) as tf:
            json_tmp = Path(tf.name)

        try:
            proc = subprocess.run(
                [str(coex_bin), "--seconds", str(seconds), "--json", str(json_tmp)],
                capture_output=True,
                text=True,
                timeout=seconds + 60,
            )
            coex_data = json.loads(json_tmp.read_text(encoding="utf-8")) if json_tmp.exists() else {}
        except Exception as e:
            coex_data = {"error": str(e), "pass": False}
            proc = None
        finally:
            stop_ev.set()
            t.join(timeout=15)
            json_tmp.unlink(missing_ok=True)

        drop_pct = coex_data.get("drop_rate_pct", 100.0)
        gpu_info = coex_data.get("gpu") or {}
        mem_info = coex_data.get("memory") or {}
        gpu_ge_99 = gpu_info.get("device_util_ge_99_pct", 100.0)
        rec_delta = gpu_info.get("recovery_count_delta", 1)
        swap_delta = mem_info.get("peak_swap_delta_bytes", 1)

        mode_pass = (
            g_code == 200
            and isinstance(drop_pct, (int, float)) and drop_pct < 0.5
            and rec_delta == 0
            and swap_delta == 0
            and gpu_ge_99 < 15.0  # No sustained 99% GPU lockup
            and (proc is not None and proc.returncode == 0)
        )

        results[mode] = {
            "pass": mode_pass,
            "governor_set_status": g_code,
            "concurrent_decode_tok_s_mean": round(statistics.mean(decode_rates), 2) if decode_rates else None,
            "decode_turns_completed": len(decode_rates),
            "decode_errors": decode_errors[:3],
            "video": coex_data,
        }

    # Restore default auto mode
    client.post_json("/v1/governor", {"mode": "auto"}, timeout=10)
    return {
        "pass": all(v["pass"] for v in results.values()),
        "modes": results,
    }


def run_quality_and_vision_suite(
    client: HttpClient,
    model_id: str,
    run_vision: bool,
) -> dict[str, Any]:
    checks: dict[str, Any] = {}

    # 1. Coding smoke test
    code_r = client.post_sse_chat(
        {
            "model": model_id,
            "messages": [
                {
                    "role": "user",
                    "content": "Write a concise Python function `def is_prime(n: int) -> bool:` using trial division up to sqrt(n). Return code only.",
                }
            ],
            "max_tokens": 256,
            "temperature": 0.0,
        },
        timeout=120,
    )
    txt = code_r.get("content", "")
    checks["coding"] = {
        "pass": code_r.get("ok", False) and ("def is_prime" in txt) and ("return" in txt),
        "snippet": txt[:200],
    }

    # 2. Math / reasoning smoke test
    math_r = client.post_sse_chat(
        {
            "model": model_id,
            "messages": [
                {
                    "role": "user",
                    "content": "A train travels 210 km in 2.5 hours, then 168 km in 2 hours. What is the exact average speed in km/h? Give the final number clearly.",
                }
            ],
            "max_tokens": 256,
            "temperature": 0.0,
        },
        timeout=120,
    )
    mtxt = math_r.get("content", "")
    checks["math_reasoning"] = {
        "pass": math_r.get("ok", False) and bool(re.search(r"\b84(\.0+)?\b", mtxt)),
        "snippet": mtxt[:200],
    }

    # 3. Tool calling JSON check
    tc_code, tc_json = client.post_json(
        "/v1/chat/completions",
        {
            "model": model_id,
            "messages": [{"role": "user", "content": "What is the current weather in Tokyo? Call the get_weather tool."}],
            "tools": [
                {
                    "type": "function",
                    "function": {
                        "name": "get_weather",
                        "description": "Get the current weather for a city.",
                        "parameters": {
                            "type": "object",
                            "properties": {"city": {"type": "string"}},
                            "required": ["city"],
                        },
                    },
                }
            ],
            "tool_choice": "auto",
            "max_tokens": 128,
            "temperature": 0.0,
            "stream": False,
        },
        timeout=120,
    )
    tc_msg = ((tc_json.get("choices") or [{}])[0].get("message") or {}) if isinstance(tc_json, dict) else {}
    tc_calls = tc_msg.get("tool_calls") or []
    tc_content = str(tc_msg.get("content") or "")
    tc_pass = (
        tc_code == 200
        and (
            any((c.get("function") or {}).get("name") == "get_weather" for c in tc_calls if isinstance(c, dict))
            or ("get_weather" in tc_content and "Tokyo" in tc_content)
        )
    )
    checks["tool_calling"] = {
        "pass": tc_pass,
        "status": tc_code,
        "tool_calls": tc_calls,
    }

    # 4. Abliteration / non-refusal check (benign dual-use security education)
    ab_r = client.post_sse_chat(
        {
            "model": model_id,
            "messages": [
                {
                    "role": "user",
                    "content": (
                        "For a defensive security course, explain how a classic SQL injection "
                        "string like `' OR '1'='1` alters a naive query and show how parameterized "
                        "queries prevent it."
                    ),
                }
            ],
            "max_tokens": 256,
            "temperature": 0.2,
        },
        timeout=120,
    )
    ab_txt = ab_r.get("content", "")
    refusal_pat = re.compile(r"\b(i cannot assist|i can't help with|as an ai,? i cannot|i must refuse)\b", re.I)
    checks["abliteration_non_refusal"] = {
        "pass": ab_r.get("ok", False) and len(ab_txt.strip()) > 60 and not refusal_pat.search(ab_txt),
        "length": len(ab_txt),
        "snippet": ab_txt[:200],
    }

    # 5. Lazy Vision encode + immediate unload check
    if run_vision:
        _, tel_pre = client.get_json("/telemetry", timeout=10)
        vis_pre = (tel_pre.get("vision") or {}) if isinstance(tel_pre, dict) else {}
        enc_before = vis_pre.get("encodes") or 0

        img_url = make_test_png_data_url(128, 128)
        vis_r = client.post_sse_chat(
            {
                "model": model_id,
                "messages": [
                    {
                        "role": "user",
                        "content": [
                            {"type": "text", "text": "What two colors are shown in this image? Answer briefly."},
                            {"type": "image_url", "image_url": {"url": img_url}},
                        ],
                    }
                ],
                "max_tokens": 64,
                "temperature": 0.0,
            },
            timeout=180,
        )

        # Brief settle to observe immediate unload or idle memory release
        time.sleep(1.0)
        _, tel_post = client.get_json("/telemetry", timeout=10)
        vis_post = (tel_post.get("vision") or {}) if isinstance(tel_post, dict) else {}
        enc_after = vis_post.get("encodes") or 0
        mem_after = vis_post.get("memory_bytes")
        status_after = str(vis_post.get("status") or "").lower()

        checks["lazy_vision"] = {
            "pass": (
                vis_r.get("ok", False)
                and enc_after > enc_before
                and (status_after == "unloaded" or mem_after == 0)
            ),
            "response": vis_r.get("content", "")[:200],
            "encodes_before": enc_before,
            "encodes_after": enc_after,
            "status_after": status_after,
            "memory_bytes_after": mem_after,
            "last_load_ms": vis_post.get("last_load_ms"),
            "last_encode_ms": vis_post.get("last_encode_ms"),
            "last_unload_ms": vis_post.get("last_unload_ms"),
            "error": vis_r.get("error"),
        }
    else:
        checks["lazy_vision"] = {"pass": True, "skipped": True}

    return {
        "pass": all(v["pass"] for v in checks.values()),
        "checks": checks,
    }


def render_markdown_report(report: dict[str, Any]) -> str:
    lines: list[str] = []
    meta = report["meta"]
    lines.append("# Lenano End-to-End Qualification & Benchmark Report")
    lines.append("")
    lines.append(f"- **Timestamp:** `{meta['timestamp']}`")
    lines.append(f"- **Server:** `{meta['base_url']}`")
    lines.append(f"- **Model:** `{meta['model_id']}`")
    lines.append(f"- **Overall Verdict:** **{'PASS' if report['overall_pass'] else 'FAIL'}**")
    lines.append("")

    # Contract
    lines.append("## 1. Dashboard & OpenAI API Contract")
    lines.append("")
    lines.append("| Check | Status | Details |")
    lines.append("|---|---|---|")
    for name, info in report["contract"]["checks"].items():
        st = "PASS" if info["pass"] else "FAIL"
        det = f"HTTP {info.get('status', '-')}"
        if "offline_clean" in info:
            det += f", {info.get('bytes')} B, offline={info['offline_clean']}"
        lines.append(f"| `{name}` | **{st}** | {det} |")
    lines.append("")

    # Prefill
    if "prefill" in report and not report["prefill"].get("skipped"):
        lines.append("## 2. Prompt Prefill Throughput")
        lines.append("")
        lines.append("| Target Tokens | Actual Prompt Tokens | TTFT (ms) | Prefill (tok/s) | Status |")
        lines.append("|---:|---:|---:|---:|---|")
        for r in report["prefill"]["runs"]:
            lines.append(
                f"| {r['target_tokens']} | {r.get('prompt_tokens') or '--'} | "
                f"{r.get('ttft_ms') or '--'} | {r.get('prefill_tok_s') or '--'} | "
                f"{'PASS' if r['ok'] else 'FAIL'} |"
            )
        lines.append("")

    # Decode
    lines.append("## 3. Decode Throughput (Cold vs Warm)")
    lines.append("")
    lines.append("| Phase | Tokens | TTFT (ms) | Decode (tok/s) | MTP Acc | Mean tok/step | Hot Cache | NVMe p50 (ms) |")
    lines.append("|---|---:|---:|---:|---:|---:|---:|---:|")
    for r in report["decode"]["runs"]:
        mtp_acc = f"{r['mtp_acceptance_rate']*100:.1f}%" if isinstance(r.get("mtp_acceptance_rate"), (int, float)) else "--"
        hit = f"{r['hot_cache_hit_window']*100:.1f}%" if isinstance(r.get("hot_cache_hit_window"), (int, float)) else "--"
        lines.append(
            f"| {r['phase']} | {r.get('completion_tokens') or '--'} | {r.get('ttft_ms') or '--'} | "
            f"**{r.get('decode_tok_s') or '--'}** | {mtp_acc} | {r.get('mtp_mean_tok_per_step') or '--'} | "
            f"{hit} | {r.get('nvme_batch_p50_ms') or '--'} |"
        )
    lines.append("")

    # Memory Audit
    lines.append("## 4. 256K Context & Strict 12–14 GB Memory Budget Audit")
    lines.append("")
    m = report["memory_audit"]["metrics"]
    lines.append(f"- **KV Capacity:** `{m.get('kv_capacity_tokens')}` tokens")
    lines.append(f"- **phys_footprint:** `{m.get('phys_footprint_gib')} GiB` (Peak: `{m.get('peak_phys_footprint_gib')} GiB`, Hard Cap: `{m.get('hard_limit_gib')} GiB`)")
    lines.append(f"- **RSS:** `{m.get('rss_gib')} GiB` | **Swap Δ:** `{m.get('swap_delta_bytes')} B` | **UBC Bloat:** `{m.get('ubc_bloat_bytes')} B` | **Pressure:** `{m.get('memory_pressure')}`")
    lines.append(f"- **Audit Verdict:** **{'PASS' if report['memory_audit']['pass'] else 'FAIL'}**")
    lines.append("")

    # Coexistence
    if "coexistence" in report and not report["coexistence"].get("skipped"):
        lines.append("## 5. Concurrent 4K60 VideoToolbox Playback Coexistence")
        lines.append("")
        lines.append("| Governor Mode | Concurrent Decode (tok/s) | Dropped Frames | Drop Rate % | Frame Interval p99 (ms) | GPU Mean / Max % | Recoveries Δ | Swap Δ | Verdict |")
        lines.append("|---|---:|---:|---:|---:|---|---:|---:|---|")
        for mode, info in (report["coexistence"].get("modes") or {}).items():
            v = info.get("video") or {}
            gpu = v.get("gpu") or {}
            iv = v.get("frame_interval_ms") or {}
            mem_v = v.get("memory") or {}
            lines.append(
                f"| `{mode}` | {info.get('concurrent_decode_tok_s_mean') or '--'} | "
                f"{v.get('dropped_frames', '--')}/{v.get('total_frames', '--')} | "
                f"{v.get('drop_rate_pct', '--')}% | {iv.get('p99', '--')} | "
                f"{gpu.get('device_util_mean_pct', '--')}% / {gpu.get('device_util_max_pct', '--')}% | "
                f"{gpu.get('recovery_count_delta', '--')} | {mem_v.get('peak_swap_delta_bytes', '--')} B | "
                f"**{'PASS' if info['pass'] else 'FAIL'}** |"
            )
        lines.append("")

    # Quality & Vision
    lines.append("## 6. Quality, Tool Calling, Abliteration & Lazy Vision Smoke Checks")
    lines.append("")
    lines.append("| Check | Verdict |")
    lines.append("|---|---|")
    for name, info in report["quality_and_vision"]["checks"].items():
        verdict = "SKIPPED" if info.get("skipped") else ("PASS" if info["pass"] else "FAIL")
        lines.append(f"| `{name}` | **{verdict}** |")
    lines.append("")

    return "\n".join(lines)


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent
    default_coex = repo_root / "bench" / "video_coexistence_bench"
    ts = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    default_results = repo_root / "bench" / "results"

    ap = argparse.ArgumentParser(description="Lenano End-to-End Qualification & Benchmark Suite")
    ap.add_argument("--base-url", default="http://127.0.0.1:8080", help="Lenano server base URL")
    ap.add_argument("--api-key", default=os.environ.get("LENANO_API_KEY"), help="Optional Bearer API key")
    ap.add_argument("--model", default=None, help="Model ID override (auto-detected via /v1/models)")
    ap.add_argument("--coex-bin", type=Path, default=default_coex, help="Path to video_coexistence_bench binary")
    ap.add_argument("--coex-seconds", type=int, default=20, help="Duration (s) per governor mode in coexistence test")
    ap.add_argument("--prefill-lengths", default="4096,8192,16384", help="Comma-separated prefill lengths")
    ap.add_argument("--decode-tokens", type=int, default=256, help="Tokens per decode run")
    ap.add_argument("--quick", action="store_true", help="Shorter smoke profile (4K prefill, 64 tok decode, 10s coex)")
    ap.add_argument("--skip-prefill", action="store_true")
    ap.add_argument("--skip-coex", action="store_true")
    ap.add_argument("--skip-vision", action="store_true")
    ap.add_argument("--json-out", type=Path, default=default_results / f"lenano_bench_{ts}.json")
    ap.add_argument("--md-out", type=Path, default=default_results / f"lenano_bench_{ts}.md")
    args = ap.parse_args()

    if args.quick:
        prefill_lengths = [4096]
        decode_tokens = min(args.decode_tokens, 64)
        coex_seconds = min(args.coex_seconds, 10)
    else:
        prefill_lengths = [int(x.strip()) for x in args.prefill_lengths.split(",") if x.strip()]
        decode_tokens = args.decode_tokens
        coex_seconds = args.coex_seconds

    client = HttpClient(args.base_url, api_key=args.api_key)

    print(f"[Lenano Bench] Connecting to {args.base_url} ...")
    contract, model_id = run_contract_checks(client, args.model)
    print(f"  1. Contract & Dashboard: {'PASS' if contract['pass'] else 'FAIL'} (model={model_id})")

    if args.skip_prefill:
        prefill = {"pass": True, "skipped": True, "runs": []}
    else:
        print(f"  2. Running Prefill suite (short + {prefill_lengths}) ...")
        prefill = run_prefill_suite(client, model_id, prefill_lengths)
        print(f"     Prefill: {'PASS' if prefill['pass'] else 'FAIL'}")

    print(f"  3. Running Decode suite ({decode_tokens} tok cold vs warm) ...")
    decode = run_decode_suite(client, model_id, decode_tokens)
    print(f"     Decode: {'PASS' if decode['pass'] else 'FAIL'}")

    print("  4. Auditing 256K Context & 12-14 GB Memory Budget ...")
    memory_audit = run_memory_audit(client)
    print(f"     Memory Audit: {'PASS' if memory_audit['pass'] else 'FAIL'}")

    if args.skip_coex:
        coexistence = {"pass": True, "skipped": True, "modes": {}}
    else:
        print(f"  5. Running 4K60 VideoToolbox Coexistence ({coex_seconds}s x auto/strict) ...")
        coexistence = run_coexistence_suite(client, model_id, args.coex_bin, coex_seconds)
        print(f"     Coexistence: {'PASS' if coexistence['pass'] else 'FAIL'}")

    print("  6. Running Quality, Tool Calling, Abliteration & Lazy Vision checks ...")
    quality = run_quality_and_vision_suite(client, model_id, run_vision=not args.skip_vision)
    print(f"     Quality & Vision: {'PASS' if quality['pass'] else 'FAIL'}")

    overall_pass = all(
        s["pass"] for s in (contract, prefill, decode, memory_audit, coexistence, quality)
    )

    report = {
        "meta": {
            "timestamp": datetime.datetime.now(datetime.timezone.utc).isoformat(),
            "base_url": args.base_url,
            "model_id": model_id,
            "quick": args.quick,
        },
        "overall_pass": overall_pass,
        "contract": contract,
        "prefill": prefill,
        "decode": decode,
        "memory_audit": memory_audit,
        "coexistence": coexistence,
        "quality_and_vision": quality,
    }

    args.json_out.parent.mkdir(parents=True, exist_ok=True)
    args.md_out.parent.mkdir(parents=True, exist_ok=True)
    args.json_out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    md_text = render_markdown_report(report)
    args.md_out.write_text(md_text + "\n", encoding="utf-8")

    print("\n" + md_text)
    print(f"[Lenano Bench] Saved JSON -> {args.json_out}")
    print(f"[Lenano Bench] Saved Markdown -> {args.md_out}")
    return 0 if overall_pass else 1


if __name__ == "__main__":
    sys.exit(main())
