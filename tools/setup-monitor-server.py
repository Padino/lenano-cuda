#!/usr/bin/env python3
"""
Lenano CUDA — Remote Setup Monitor (Localhost-Only Web UI + LAN/Tailscale Log Ingest)

- Web Dashboard & Read APIs (GET /, /api/sessions, /api/logs/<id>):
    STRICTLY localhost-only (127.0.0.1 / ::1). Requests from any other IP receive 403 Forbidden.
- Telemetry Ingest API (POST /api/report):
    Accepts live setup status, download progress, hardware info, and un-truncated log lines
    from LenanoCUDA-Setup.exe running on a Windows machine on LAN or Tailscale, and writes
    complete logs to logs/remote-setup/<session_id>.log for instant debugging.
"""

import argparse
import http.server
import json
import pathlib
import re
import socketserver
import threading
import time
from urllib.parse import urlparse

ROOT = pathlib.Path(__file__).resolve().parent.parent
LOG_DIR = ROOT / "logs" / "remote-setup"
LOG_DIR.mkdir(parents=True, exist_ok=True)

LOCK = threading.Lock()
SESSIONS: dict[str, dict] = {}
DEFAULT_UPDATE_URL = "https://github.com/Padino/lenano-cuda/releases/latest/download/LenanoCUDA-Setup.exe"

HTML_PAGE = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Lenano CUDA — Remote Setup Monitor (Localhost)</title>
<style>
  :root{--ink:#130c0e;--side:#0e090b;--slate:#201417;--text:#f6eff1;--muted:#b29ca2;--crimson:#ef4444;--ruby:#f87171;--amber:#ffbd5c;--green:#4ade80;--rule:rgba(255,255,255,.10)}
  *{box-sizing:border-box;margin:0;padding:0}
  body{background:var(--ink);color:var(--text);font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,sans-serif;height:100vh;display:flex;flex-direction:column}
  header{background:var(--side);border-bottom:1px solid var(--rule);padding:14px 20px;display:flex;align-items:center;gap:14px;justify-content:space-between}
  .brand{display:flex;align-items:center;gap:10px}
  .logo{width:32px;height:32px;border-radius:8px;background:rgba(239,68,68,.16);border:1px solid rgba(239,68,68,.45);display:grid;place-items:center;font-weight:800;color:var(--crimson)}
  .pill{font-size:11px;font-weight:600;padding:3px 9px;border-radius:999px;background:rgba(239,68,68,.16);color:var(--ruby);font-family:ui-monospace,SFMono-Regular,Menlo,monospace}
  .pill.ok{background:rgba(74,222,128,.16);color:var(--green)}
  .pill.warn{background:rgba(255,189,92,.16);color:var(--amber)}
  main{flex:1;display:grid;grid-template-columns:280px 1fr;min-height:0}
  aside{background:var(--side);border-right:1px solid var(--rule);padding:14px;overflow-y:auto}
  aside h3{font-size:11px;text-transform:uppercase;letter-spacing:.08em;color:var(--muted);margin-bottom:10px}
  .sess{padding:10px 12px;border-radius:8px;background:var(--slate);border:1px solid var(--rule);margin-bottom:8px;cursor:pointer}
  .sess.active{border-color:var(--crimson);background:#2c161a}
  .sess .name{font-weight:700;font-size:13px;display:flex;justify-content:space-between}
  .sess .meta{font-size:11px;color:var(--muted);margin-top:4px;font-family:ui-monospace,monospace}
  .content{padding:18px 22px;display:flex;flex-direction:column;gap:14px;min-height:0}
  .grid{display:grid;grid-template-columns:repeat(4,1fr);gap:10px}
  .card{background:var(--slate);border:1px solid var(--rule);border-radius:10px;padding:12px 14px}
  .card .lbl{font-size:11px;color:var(--muted);margin-bottom:4px}
  .card .val{font-size:14px;font-weight:700;font-family:ui-monospace,monospace;word-break:break-word}
  .prog-wrap{background:var(--slate);border:1px solid var(--rule);border-radius:10px;padding:14px}
  .prog-head{display:flex;justify-content:space-between;align-items:center;margin-bottom:8px}
  .bar{height:10px;border-radius:999px;background:rgba(255,255,255,.08);overflow:hidden}
  .bar>div{height:100%;background:linear-gradient(90deg,var(--crimson),var(--ruby));transition:width .25s ease}
  .log-wrap{flex:1;min-height:0;background:#0c0809;border:1px solid var(--rule);border-radius:10px;display:flex;flex-direction:column}
  .log-bar{padding:8px 12px;border-bottom:1px solid var(--rule);display:flex;justify-content:space-between;align-items:center;gap:8px}
  .btn{background:var(--slate);color:var(--text);border:1px solid var(--rule);border-radius:6px;padding:5px 10px;font-size:12px;font-weight:600;cursor:pointer}
  .btn:hover{border-color:var(--crimson)}
  pre{flex:1;overflow:auto;padding:12px;font-size:12px;line-height:1.45;font-family:ui-monospace,SFMono-Regular,Menlo,Consolas,monospace;color:#e0d4d8;white-space:pre-wrap;word-break:break-word}
  .empty{color:var(--muted);padding:32px;text-align:center;line-height:1.6}
</style>
</head>
<body>
<header>
  <div class="brand">
    <div class="logo">L</div>
    <div>
      <div style="font-weight:800;font-size:16px">Lenano CUDA · Remote Setup Monitor</div>
      <div style="font-size:11px;color:var(--muted)">Localhost-only debug UI (127.0.0.1) · Live logs saved to logs/remote-setup/</div>
    </div>
  </div>
  <div style="display:flex;gap:8px;align-items:center">
    <span class="pill" id="ingestUrlPill">POST /api/report</span>
    <span class="pill ok" id="liveDot">Listening</span>
  </div>
</header>
<main>
  <aside>
    <h3>Active &amp; Recent Installs</h3>
    <div id="sessionList"><div class="empty">Waiting for LenanoCUDA-Setup.exe...</div></div>
  </aside>
  <section class="content">
    <div class="grid">
      <div class="card"><div class="lbl">Machine / IP</div><div class="val" id="mHost">—</div></div>
      <div class="card"><div class="lbl">NVIDIA GPU</div><div class="val" id="mGpu">—</div></div>
      <div class="card"><div class="lbl">VRAM / RAM</div><div class="val" id="mMem">—</div></div>
      <div class="card"><div class="lbl">Install Dir / Disk</div><div class="val" id="mDir">—</div></div>
    </div>
    <div class="prog-wrap">
      <div class="prog-head">
        <strong id="stageTitle" style="color:var(--ruby)">Waiting for remote installer connection...</strong>
        <span class="pill" id="stagePct">0%</span>
      </div>
      <div class="bar"><div id="barFill" style="width:0%"></div></div>
      <div id="stageDetail" style="margin-top:8px;font-size:12px;color:var(--muted);font-family:ui-monospace,monospace">Paste your Mac's /api/report URL into the "Remote Monitor URL" box in LenanoCUDA-Setup.exe</div>
    </div>
    <div class="log-wrap">
      <div class="log-bar">
        <span style="font-size:12px;color:var(--muted)" id="logMeta">0 lines</span>
        <div style="display:flex;gap:6px;flex-wrap:wrap;align-items:center">
          <label style="font-size:12px;color:var(--muted);display:flex;align-items:center;gap:4px">
            <input type="checkbox" id="autoScroll" checked> Auto-scroll
          </label>
          <button class="btn" id="btnRetry" style="border-color:rgba(255,189,92,.45);color:var(--amber)">Remote Retry (Sync Scripts)</button>
          <button class="btn" id="btnUpdate" style="border-color:rgba(239,68,68,.55);color:var(--ruby)">Remote Update EXE &amp; Finish</button>
          <button class="btn" id="btnCopy">Copy Full Log</button>
          <button class="btn" id="btnDl">Download .log</button>
        </div>
      </div>
      <pre id="logBox"></pre>
    </div>
  </section>
</main>
<script>
let selectedId = null;
let lastLogLen = 0;

async function poll() {
  try {
    const r = await fetch('/api/sessions');
    const data = await r.json();
    const list = data.sessions || [];
    const el = document.getElementById('sessionList');
    if (!list.length) {
      el.innerHTML = '<div class="empty">Waiting for LenanoCUDA-Setup.exe...</div>';
      return;
    }
    if (!selectedId || !list.find(s => s.id === selectedId)) selectedId = list[0].id;
    el.innerHTML = list.map(s => {
      const pct = Math.round((s.progress || 0) * 100);
      const badge = s.finished ? (s.success ? 'OK' : 'ERR') : (pct + '%');
      return `<div class="sess ${s.id===selectedId?'active':''}" onclick="selectSess('${s.id}')">
        <div class="name"><span>${s.host || s.id}</span><span style="color:${s.finished?(s.success?'var(--green)':'var(--amber)'):'var(--ruby)'}">${badge}</span></div>
        <div class="meta">${s.stage || ''} · ${s.log_lines || 0} lines</div>
      </div>`;
    }).join('');

    const cur = list.find(s => s.id === selectedId);
    if (cur) {
      const vtag = cur.exe_version ? (' · exe v' + cur.exe_version) : '';
      const cmdtag = cur.pending_command ? (' · queued: ' + cur.pending_command) : '';
      document.getElementById('mHost').textContent = (cur.host || cur.id) + ' (' + (cur.remote_ip || '') + ')' + vtag;
      document.getElementById('mGpu').textContent = cur.gpu || '—';
      document.getElementById('mMem').textContent = (cur.vram || '—') + ' · ' + (cur.ram || '—');
      document.getElementById('mDir').textContent = (cur.install_dir || '—');
      const pct = Math.round((cur.progress || 0) * 100);
      document.getElementById('stageTitle').textContent = cur.error ? ('ERROR: ' + cur.error) : (cur.stage || 'Running...');
      document.getElementById('stageTitle').style.color = cur.error ? 'var(--amber)' : (cur.success ? 'var(--green)' : 'var(--ruby)');
      document.getElementById('stagePct').textContent = pct + '%';
      document.getElementById('barFill').style.width = pct + '%';
      document.getElementById('stageDetail').textContent = (cur.detail || '') + cmdtag;
      document.getElementById('logMeta').textContent = (cur.log_lines || 0) + ' lines · file: logs/remote-setup/' + cur.id + '.log';

      if ((cur.log_lines || 0) !== lastLogLen) {
        const lr = await fetch('/api/logs/' + encodeURIComponent(cur.id));
        const txt = await lr.text();
        const box = document.getElementById('logBox');
        box.textContent = txt;
        lastLogLen = cur.log_lines || 0;
        if (document.getElementById('autoScroll').checked) box.scrollTop = box.scrollHeight;
      }
    }
  } catch (e) {}
}

function selectSess(id) { selectedId = id; lastLogLen = -1; poll(); }
async function sendRemoteCmd(cmd, btn, idleLabel) {
  if (!selectedId) return;
  btn.textContent = 'Queued...';
  await fetch('/api/sessions/' + encodeURIComponent(selectedId) + '/command', {
    method: 'POST',
    headers: {'Content-Type': 'application/json'},
    body: JSON.stringify({command: cmd})
  });
  setTimeout(() => btn.textContent = idleLabel, 2000);
  poll();
}
document.getElementById('btnRetry').onclick = (e) => sendRemoteCmd('retry', e.target, 'Remote Retry (Sync Scripts)');
document.getElementById('btnUpdate').onclick = (e) => sendRemoteCmd('self_update', e.target, 'Remote Update EXE & Finish');
document.getElementById('btnCopy').onclick = async () => {
  await navigator.clipboard.writeText(document.getElementById('logBox').textContent);
  document.getElementById('btnCopy').textContent = 'Copied!';
  setTimeout(() => document.getElementById('btnCopy').textContent = 'Copy Full Log', 1500);
};
document.getElementById('btnDl').onclick = () => {
  if (!selectedId) return;
  window.location = '/api/logs/' + encodeURIComponent(selectedId) + '?download=1';
};

setInterval(poll, 700);
poll();
</script>
</body>
</html>
"""


def sanitize_id(raw: str) -> str:
    cleaned = re.sub(r"[^A-Za-z0-9._-]+", "_", raw or "windows-pc").strip("_")
    return cleaned[:64] or "windows-pc"


def is_localhost(addr: str) -> bool:
    return addr in ("127.0.0.1", "::1", "::ffff:127.0.0.1")


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        return

    def _send(self, code: int, body: bytes, ctype: str = "application/json", extra_headers=None):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        if extra_headers:
            for k, v in extra_headers.items():
                self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        # Strictly localhost-only for the dashboard & reading logs!
        if not is_localhost(self.client_address[0]):
            self._send(403, b'{"error":"dashboard is localhost-only"}')
            return

        parsed = urlparse(self.path)
        if parsed.path in ("/", "/index.html"):
            self._send(200, HTML_PAGE.encode("utf-8"), "text/html; charset=utf-8")
            return

        if parsed.path == "/api/sessions":
            with LOCK:
                ordered = sorted(SESSIONS.values(), key=lambda x: x.get("updated_at", 0), reverse=True)
                summary = [{k: v for k, v in s.items() if k != "logs"} for s in ordered]
            self._send(200, json.dumps({"sessions": summary}).encode("utf-8"))
            return

        if parsed.path.startswith("/api/logs/"):
            sid = sanitize_id(parsed.path[len("/api/logs/"):])
            log_file = LOG_DIR / f"{sid}.log"
            if log_file.exists():
                data = log_file.read_bytes()
            else:
                with LOCK:
                    data = "\n".join(SESSIONS.get(sid, {}).get("logs", [])).encode("utf-8")
            hdrs = {}
            if "download=1" in (parsed.query or ""):
                hdrs["Content-Disposition"] = f'attachment; filename="{sid}-setup.log"'
            self._send(200, data, "text/plain; charset=utf-8", hdrs)
            return

        self._send(404, b'{"error":"not found"}')

    def do_POST(self):
        parsed = urlparse(self.path)

        # Localhost-only remote control endpoint: queue "retry" or "self_update" for a remote session
        if parsed.path.startswith("/api/sessions/") and parsed.path.endswith("/command"):
            if not is_localhost(self.client_address[0]):
                self._send(403, b'{"error":"remote commands are localhost-only"}')
                return
            sid = sanitize_id(parsed.path[len("/api/sessions/"):-len("/command")])
            try:
                length = int(self.headers.get("Content-Length", "0"))
                payload = json.loads(self.rfile.read(min(length, 65536)).decode("utf-8", errors="replace"))
            except Exception as exc:
                self._send(400, json.dumps({"error": str(exc)}).encode("utf-8"))
                return
            cmd = str(payload.get("command") or "")
            if cmd not in ("retry", "self_update"):
                self._send(400, b'{"error":"command must be retry or self_update"}')
                return
            update_url = str(payload.get("update_url") or DEFAULT_UPDATE_URL)
            with LOCK:
                sess = SESSIONS.get(sid)
                if not sess:
                    self._send(404, b'{"error":"session not found"}')
                    return
                sess["pending_command"] = cmd
                sess["pending_update_url"] = update_url
            self._send(200, json.dumps({"ok": True, "session_id": sid, "command": cmd, "update_url": update_url}).encode("utf-8"))
            return

        if parsed.path != "/api/report":
            self._send(404, b'{"error":"not found"}')
            return

        try:
            length = int(self.headers.get("Content-Length", "0"))
            raw = self.rfile.read(min(length, 4 * 1024 * 1024))
            payload = json.loads(raw.decode("utf-8", errors="replace"))
        except Exception as exc:
            self._send(400, json.dumps({"error": str(exc)}).encode("utf-8"))
            return

        sid = sanitize_id(payload.get("session_id") or payload.get("host") or self.client_address[0])
        now = time.time()
        cmd_to_send = ""
        update_url = ""
        with LOCK:
            sess = SESSIONS.setdefault(sid, {
                "id": sid,
                "host": payload.get("host") or sid,
                "remote_ip": self.client_address[0],
                "started_at": now,
                "updated_at": now,
                "logs": [],
                "log_lines": 0,
                "pending_command": "",
                "pending_update_url": DEFAULT_UPDATE_URL,
            })
            sess["updated_at"] = now
            sess["remote_ip"] = self.client_address[0]
            for key in ("host", "exe_version", "gpu", "vram", "ram", "disk", "install_dir", "stage", "detail", "progress", "step", "installing", "finished", "success", "error", "vibe"):
                if key in payload and payload[key] is not None:
                    sess[key] = payload[key]

            if payload.get("reset_log"):
                sess["logs"] = []
                sess["log_lines"] = 0
                (LOG_DIR / f"{sid}.log").write_text("", encoding="utf-8")

            new_lines = payload.get("lines") or []
            if new_lines:
                sess["logs"].extend(new_lines)
                sess["log_lines"] = len(sess["logs"])
                with (LOG_DIR / f"{sid}.log").open("a", encoding="utf-8") as f:
                    for ln in new_lines:
                        f.write(str(ln) + "\n")

            if sess.get("pending_command"):
                cmd_to_send = sess["pending_command"]
                update_url = sess.get("pending_update_url") or DEFAULT_UPDATE_URL
                sess["pending_command"] = ""

        resp = {"ok": True}
        if cmd_to_send:
            resp["command"] = cmd_to_send
            if cmd_to_send == "self_update":
                resp["update_url"] = update_url
        self._send(200, json.dumps(resp).encode("utf-8"))


class ThreadedHTTPServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def main():
    ap = argparse.ArgumentParser(description="Lenano CUDA Remote Setup Monitor (Localhost UI + LAN/Tailscale ingest)")
    ap.add_argument("--bind", default="0.0.0.0", help="Bind interface for POST /api/report (GET UI is always strictly 127.0.0.1)")
    ap.add_argument("--port", type=int, default=8090)
    args = ap.parse_args()

    srv = ThreadedHTTPServer((args.bind, args.port), Handler)
    print(f"[Lenano Setup Monitor] Localhost Web UI: http://127.0.0.1:{args.port}/ (strictly localhost-only)", flush=True)
    print(f"[Lenano Setup Monitor] Ingest endpoint:  POST http://<this-host>:{args.port}/api/report", flush=True)
    print(f"[Lenano Setup Monitor] Log directory:    {LOG_DIR}", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
