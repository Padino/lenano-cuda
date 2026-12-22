#!/usr/bin/env python3
"""
Unit tests verifying Lenano's offline Strata dashboard, telemetry schema v1
bindings, benchmark suite helpers, and launcher scripts.
"""

from __future__ import annotations

import base64
import importlib.util
import py_compile
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
DASHBOARD_HTML = REPO_ROOT / "web" / "dashboard.html"
BENCH_PY = REPO_ROOT / "bench" / "run_lenano_bench.py"
SCRIPTS_DIR = REPO_ROOT / "scripts"


def load_bench_module():
    spec = importlib.util.spec_from_file_location("run_lenano_bench", BENCH_PY)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class TestDashboardOfflineAndStructure(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.html = DASHBOARD_HTML.read_text(encoding="utf-8")

    def test_zero_external_urls(self) -> None:
        """Dashboard must be 100% offline with zero CDN, font, or external URLs."""
        matches = re.findall(r"https?://[^\s'\"<>]+", self.html)
        self.assertEqual(matches, [], f"Found disallowed external URLs: {matches}")

    def test_script_block_valid_js_via_node(self) -> None:
        node = shutil.which("node")
        self.assertIsNotNone(node, "node is required for JS syntax verification")
        scripts = re.findall(r"<script[^>]*>(.*?)</script>", self.html, re.S)
        self.assertEqual(len(scripts), 1, "Expected exactly one inline <script> block")
        with tempfile.NamedTemporaryFile("w", suffix=".js", delete=True) as tf:
            tf.write(scripts[0])
            tf.flush()
            res = subprocess.run([node, "--check", tf.name], capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, f"node --check failed:\n{res.stderr}")

    def test_strata_tokens_and_theme_persistence(self) -> None:
        for token in (
            "--st-bg:", "--st-surface:", "--st-surface-2:", "--st-line:",
            "--st-accent:", "--st-info:", "--st-warn:", "--st-danger:",
            'data-theme="dark"', 'data-theme="light"',
            'localStorage.setItem("lenano.theme"', 'localStorage.getItem("lenano.theme"',
        ):
            self.assertIn(token, self.html)

    def test_header_routing_and_core_panels(self) -> None:
        required_markers = [
            "height: 60px;",
            'data-route="/"',
            'data-route="/monitor"',
            "history.pushState",
            "popstate",
            "MXFP4",
            "12 GB soft",
            "14 GB hard",
            "UBC Bloat:",
            "29-Bank Heatmap",
            "F_NOCACHE=1",
            "ZeroCopy MTLBuffer",
            "13.71",
            "262,144",
            "524288",
            "1048576",
            "/v1/context",
            "prefillLoadFill",
            "hdrCtxPill",
            "kvFreeTok",
            "--st-accent: #ef4444;",
            "POST",
            "/v1/governor",
            "Watchdog Recoveries:",
            "0 MiB RAM",
            "/v1/chat/completions",
            "include_usage: true",
            "reasoning_content",
            "image_url",
        ]
        for marker in required_markers:
            self.assertIn(marker, self.html, f"Missing required dashboard feature: {marker}")

    def test_telemetry_schema_v1_field_bindings(self) -> None:
        """All key Telemetry Schema v1 fields from PLATFORM_AND_BENCH_SPEC.md §4.4 must be bound."""
        schema_fields = [
            "instance",
            "uptime_s",
            "decode_tok_s",
            "prefill_tok_s",
            "raw_step_s",
            "ttft_last_ms",
            "moe_cache",
            "hit_rate_window",
            "hit_rate_lifetime",
            "resident_experts",
            "evictions_per_s",
            "prefetch_hit_rate",
            "avg_cold_k",
            "nvme_p50_ms",
            "nvme_p95_ms",
            "nvme_stream",
            "f_nocache_enforced",
            "zero_copy_mtlbuffer",
            "ceiling_gbs",
            "live_gbs",
            "batch_lat_p50_ms",
            "batch_lat_p95_ms",
            "batch_lat_p99_ms",
            "ubc_bloat_bytes",
            "position_accept_rates",
            "mean_tokens_per_step",
            "io_amortization_x",
            "kv_cache",
            "capacity_tokens",
            "used_tokens",
            "full_attn_bytes",
            "recurrent_state_bytes",
            "prefix_hit_rate",
            "memory_budget",
            "phys_footprint_bytes",
            "peak_phys_footprint_bytes",
            "rss_bytes",
            "swap_delta_bytes",
            "memory_pressure",
            "dense_and_shared",
            "hot_expert_arena",
            "mtp_and_scratch",
            "gpu_governor",
            "device_util_pct",
            "renderer_util_pct",
            "tiler_util_pct",
            "governor_mode",
            "governor_state",
            "target_util_pct",
            "inter_commit_yield_us",
            "recovery_count",
            "idle_remaining_s",
            "idle_timeout_s",
            "last_load_ms",
            "last_encode_ms",
            "last_unload_ms",
            "active_requests",
            "activity",
        ]
        for field in schema_fields:
            self.assertIn(field, self.html, f"Telemetry schema v1 field not bound in dashboard.html: {field}")

    def test_29_moe_bank_block_map_matches_architecture(self) -> None:
        m = re.search(r"DEFAULT_BANK_BLOCKS\s*=\s*\[([^\]]+)\]", self.html)
        self.assertIsNotNone(m, "DEFAULT_BANK_BLOCKS not found")
        blocks = [int(x.strip()) for x in m.group(1).split(",") if x.strip()]
        expected = [
            3, 4, 5, 7, 8, 9, 10, 12, 13, 14, 15, 17, 18, 19,
            20, 22, 23, 24, 25, 27, 28, 29, 30, 32, 33, 34, 36, 37, 40,
        ]
        self.assertEqual(len(blocks), 29)
        self.assertEqual(blocks, expected)


class TestBenchSuiteAndScripts(unittest.TestCase):
    def test_bench_script_syntax_and_helpers(self) -> None:
        py_compile.compile(str(BENCH_PY), doraise=True)
        mod = load_bench_module()

        # Verify pure-Python PNG data URL generator produces a valid PNG
        url = mod.make_test_png_data_url(64, 64)
        self.assertTrue(url.startswith("data:image/png;base64,"))
        raw = base64.b64decode(url.split(",", 1)[1])
        self.assertTrue(raw.startswith(b"\x89PNG\r\n\x1a\n"))
        self.assertIn(b"IHDR", raw)
        self.assertIn(b"IEND", raw)

        # Verify synthetic prefill prompt generator scales cleanly
        p4k = mod.make_synthetic_prompt(4096, "test-4k")
        p8k = mod.make_synthetic_prompt(8192, "test-8k")
        self.assertGreater(len(p8k), len(p4k) * 1.8)

        # Verify Markdown report renderer works on a mock report
        mock_report = {
            "meta": {"timestamp": "2026-12-21T00:00:00Z", "base_url": "http://127.0.0.1:8080", "model_id": "test"},
            "overall_pass": True,
            "contract": {"pass": True, "checks": {"GET /": {"pass": True, "status": 200, "bytes": 1000, "offline_clean": True}}},
            "prefill": {"pass": True, "runs": [{"target_tokens": 4096, "ok": True, "prompt_tokens": 4096, "ttft_ms": 4000.0, "prefill_tok_s": 1024.0}]},
            "decode": {"pass": True, "runs": [{"phase": "warm", "ok": True, "completion_tokens": 256, "ttft_ms": 120.0, "decode_tok_s": 42.5, "mtp_acceptance_rate": 0.55, "mtp_mean_tok_per_step": 2.6, "hot_cache_hit_window": 0.72, "nvme_batch_p50_ms": 1.3}]},
            "memory_audit": {"pass": True, "metrics": {"kv_capacity_tokens": 262144, "phys_footprint_gib": 12.6, "peak_phys_footprint_gib": 13.1, "rss_gib": 12.8, "hard_limit_gib": 14.0, "swap_delta_bytes": 0, "ubc_bloat_bytes": 0, "memory_pressure": "normal"}},
            "coexistence": {"pass": True, "modes": {"auto": {"pass": True, "concurrent_decode_tok_s_mean": 38.2, "video": {"dropped_frames": 0, "total_frames": 1200, "drop_rate_pct": 0.0, "frame_interval_ms": {"p99": 17.5}, "gpu": {"device_util_mean_pct": 78.0, "device_util_max_pct": 88.0, "recovery_count_delta": 0}, "memory": {"peak_swap_delta_bytes": 0}}}}},
            "quality_and_vision": {"pass": True, "checks": {"coding": {"pass": True}, "lazy_vision": {"pass": True}}},
        }
        md = mod.render_markdown_report(mock_report)
        self.assertIn("PASS", md)
        self.assertIn("262144", md)

    def test_launcher_scripts_syntax_and_permissions(self) -> None:
        expected_scripts = ("build.sh", "pack-model.sh", "start.sh", "benchmark.sh", "install-app.sh")
        for name in expected_scripts:
            p = SCRIPTS_DIR / name
            self.assertTrue(p.is_file(), f"Missing script: {p}")
            self.assertTrue(bool(p.stat().st_mode & 0o111), f"Script not executable: {p}")
            res = subprocess.run(["bash", "-n", str(p)], capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, f"bash -n failed for {name}: {res.stderr}")
            content = p.read_text(encoding="utf-8")
            self.assertNotRegex(content, r"sk-[A-Za-z0-9]{16,}", f"Potential hardcoded secret in {name}")


if __name__ == "__main__":
    unittest.main()
