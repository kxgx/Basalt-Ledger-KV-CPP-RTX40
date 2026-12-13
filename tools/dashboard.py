"""Read-only local dashboard for the Ledger reproduction.

Shows the result table from a summary JSON, and optionally live prefill progress
and per-question lines from a running benchmark. Writes nothing to disk.

    python tools/dashboard.py --results results/summary.json
    python tools/dashboard.py --results results/summary.json \
        --server-log /path/to/llama-server.log --client-log /path/to/bench.err

Then open http://127.0.0.1:8770/
"""

import argparse
import ctypes
import json
import re
import subprocess
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ARGS = None
GPU_CACHE = {"t": 0.0, "v": None}
LOCK = threading.Lock()

PROG_RE = re.compile(
    r"n_tokens =\s*(\d+), progress = ([\d.]+), t =\s*([\d.]+) s / ([\d.]+) tokens per second")
Q_RE = re.compile(r"^\[(\d+)\]\s+(\S+)\s+(single|four)\s+ok=(\d) em=(\d)\s+(\d+)ms")

PAGE = """<!doctype html>
<html lang="en"><head><meta charset="utf-8"><title>__TITLE__</title>
<style>
 :root{--bg:#0e1116;--panel:#161b22;--line:#232a33;--fg:#e6edf3;--dim:#8b949e;
       --ok:#3fb950;--bad:#f85149;--acc:#58a6ff}
 *{box-sizing:border-box}
 body{margin:0;background:var(--bg);color:var(--fg);
      font:14px/1.5 ui-monospace,SFMono-Regular,Menlo,Consolas,monospace}
 .wrap{max-width:1040px;margin:0 auto;padding:24px}
 h1{font-size:18px;margin:0 0 4px;font-weight:600}
 .sub{color:var(--dim);margin-bottom:20px;font-size:12px}
 .pill{display:inline-block;padding:2px 10px;border-radius:10px;font-size:12px;
       border:1px solid var(--line);margin-left:8px;color:var(--acc);border-color:#1f4f7a}
 .card{background:var(--panel);border:1px solid var(--line);border-radius:10px;
       padding:16px;margin-bottom:16px}
 .row{display:flex;gap:16px;flex-wrap:wrap}
 .row>.card{flex:1 1 180px;margin-bottom:0}
 .k{color:var(--dim);font-size:12px;margin-bottom:6px}
 .v{font-size:20px;font-weight:600} .v small{font-size:12px;color:var(--dim);font-weight:400}
 .bar{height:10px;background:#0b0f14;border-radius:6px;overflow:hidden;margin:12px 0 8px}
 .bar>i{display:block;height:100%;background:linear-gradient(90deg,#1f6feb,#58a6ff);width:0}
 table{width:100%;border-collapse:collapse;font-size:13px}
 th,td{text-align:left;padding:7px 8px;border-bottom:1px solid var(--line)}
 th{color:var(--dim);font-weight:500}
 td.num{font-variant-numeric:tabular-nums}
 .ok{color:var(--ok)} .bad{color:var(--bad)} .dim{color:var(--dim)}
 pre{background:#0b0f14;border:1px solid var(--line);border-radius:8px;padding:12px;
     overflow:auto;max-height:220px;font-size:12px;color:var(--dim);margin:0}
</style></head><body><div class="wrap">
 <h1>__TITLE__<span class="pill" id="pill">–</span></h1>
 <div class="sub" id="sub">–</div>
 <div class="card" id="progcard" style="display:none">
   <div class="k">prefill progress</div>
   <div class="bar"><i id="bar"></i></div>
   <div><span class="v" id="pct">–</span> <span class="dim" id="tok"></span></div>
   <div class="dim" id="eta"></div>
 </div>
 <div class="row">
   <div class="card"><div class="k">GPU memory</div><div class="v" id="vram">–</div></div>
   <div class="card"><div class="k">GPU util</div><div class="v" id="util">–</div></div>
   <div class="card"><div class="k">free RAM</div><div class="v" id="ram">–</div></div>
 </div>
 <div class="card"><div class="k">results</div>
   <table><thead><tr><th>set</th><th>arm</th><th>ours</th><th>paper</th></tr></thead>
   <tbody id="res"></tbody></table></div>
 <div class="card" id="qcard" style="display:none">
   <div class="k">per question (last 30)</div>
   <table><thead><tr><th>#</th><th>id</th><th>kind</th><th>ok</th><th>exact</th><th>ms</th></tr></thead>
   <tbody id="qs"></tbody></table>
   <div class="dim" id="qsum" style="margin-top:8px"></div></div>
</div>
<script>
const fmt=n=>n==null?'–':n.toLocaleString();
const mins=s=>s==null?'–':(s>3600?(s/3600).toFixed(1)+' h':Math.round(s/60)+' min');
async function tick(){
 let s; try{ s=await (await fetch('/api/state',{cache:'no-store'})).json(); }
 catch(e){ document.getElementById('pill').textContent='server stopped'; return; }
 document.getElementById('sub').textContent = s.subtitle || '';
 document.getElementById('pill').textContent = s.finished ? 'finished' : (s.progress ? 'running' : 'idle');
 document.getElementById('vram').innerHTML = fmt(s.gpu.used_mib)+' <small>/ '+fmt(s.gpu.total_mib)+' MiB</small>';
 document.getElementById('util').innerHTML = s.gpu.util_pct+' <small>%</small>';
 document.getElementById('ram').innerHTML = s.ram.free_gb+' <small>/ '+s.ram.total_gb+' GB</small>';
 if(s.progress){
   document.getElementById('progcard').style.display='';
   const p=s.progress, pct=Math.min(100,p.progress*100);
   document.getElementById('bar').style.width=pct.toFixed(2)+'%';
   document.getElementById('pct').textContent=pct.toFixed(1)+'%';
   document.getElementById('tok').textContent='  '+fmt(p.tokens)+' / '+fmt(p.total);
   document.getElementById('eta').textContent='elapsed '+mins(p.elapsed_s)+' · eta '+mins(p.eta_s);
 }
 const rows=(s.results||[]).map(r=>{
   const bad=r.ours && r.ours.split('/')[0]!==r.ours.split('/')[1];
   return `<tr><td>${r.set}</td><td class="dim">${r.arm}</td>
     <td class="num ${bad?'bad':'ok'}">${r.ours||'–'}</td>
     <td class="num dim">${r.paper||''}</td></tr>`;});
 document.getElementById('res').innerHTML=rows.join('')||'<tr><td colspan=4 class=dim>no results</td></tr>';
 if(s.questions && s.questions.length){
   document.getElementById('qcard').style.display='';
   document.getElementById('qs').innerHTML=s.questions.map(q=>`<tr><td class="dim">${q.idx}</td>
     <td>${q.id}</td><td class="dim">${q.cat}</td><td class="${q.ok?'ok':'bad'}">${q.ok?'✔':'✘'}</td>
     <td class="${q.em?'ok':'dim'}">${q.em?'✔':'·'}</td><td class="dim">${q.ms}ms</td></tr>`).join('');
   document.getElementById('qsum').textContent=`answered ${s.question_count}, correct ${s.question_ok}`;
 }
}
tick(); setInterval(tick,2000);
</script></body></html>"""


class MEMORYSTATUSEX(ctypes.Structure):
    _fields_ = [("dwLength", ctypes.c_ulong), ("dwMemoryLoad", ctypes.c_ulong),
                ("ullTotalPhys", ctypes.c_ulonglong), ("ullAvailPhys", ctypes.c_ulonglong),
                ("ullTotalPageFile", ctypes.c_ulonglong), ("ullAvailPageFile", ctypes.c_ulonglong),
                ("ullTotalVirtual", ctypes.c_ulonglong), ("ullAvailVirtual", ctypes.c_ulonglong),
                ("ullAvailExtendedVirtual", ctypes.c_ulonglong)]


def ram():
    st = MEMORYSTATUSEX()
    st.dwLength = ctypes.sizeof(st)
    ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(st))
    return {"total_gb": round(st.ullTotalPhys / 2**30, 1),
            "free_gb": round(st.ullAvailPhys / 2**30, 1)}


def gpu():
    now = time.time()
    with LOCK:
        if now - GPU_CACHE["t"] < 2.0 and GPU_CACHE["v"] is not None:
            return GPU_CACHE["v"]
    v = {"used_mib": 0, "total_mib": 0, "util_pct": 0}
    try:
        out = subprocess.run(
            ["nvidia-smi", "--query-gpu=memory.used,memory.total,utilization.gpu",
             "--format=csv,noheader,nounits"],
            capture_output=True, text=True, timeout=5).stdout.strip().splitlines()[0]
        used, total, util = [int(x.strip()) for x in out.split(",")]
        v = {"used_mib": used, "total_mib": total, "util_pct": util}
    except Exception:
        pass
    with LOCK:
        GPU_CACHE["t"], GPU_CACHE["v"] = now, v
    return v


def tail_lines(path, n):
    try:
        return Path(path).read_text(encoding="utf-8", errors="replace").splitlines()[-n:]
    except Exception:
        return []


def progress():
    if not ARGS.server_log:
        return None
    last = None
    for line in tail_lines(ARGS.server_log, 4000):
        m = PROG_RE.search(line)
        if m:
            last = m
    if not last:
        return None
    n, _p, t, tps = last.groups()
    n, tps = int(n), float(tps)
    return {"tokens": n, "total": ARGS.total_tokens,
            "progress": n / ARGS.total_tokens if ARGS.total_tokens else 0,
            "elapsed_s": float(t), "tokens_per_sec": tps,
            "eta_s": max(0.0, (ARGS.total_tokens - n) / tps) if tps else None}


def questions():
    if not ARGS.client_log:
        return []
    out = []
    for line in tail_lines(ARGS.client_log, 400):
        m = Q_RE.match(line.strip())
        if m:
            idx, qid, cat, ok, em, ms = m.groups()
            out.append({"idx": int(idx), "id": qid, "cat": cat,
                        "ok": int(ok), "em": int(em), "ms": int(ms)})
    return out


def results():
    try:
        doc = json.loads(Path(ARGS.results).read_text(encoding="utf-8"))
    except Exception:
        return []
    rows = []
    for key, arm in doc.get("arms", {}).items():
        ours = f"{arm.get('ok')}/{arm.get('n')}"
        rows.append({"set": arm.get("set", key), "arm": arm.get("arm", key),
                     "ours": ours, "paper": str(arm.get("paper", ""))})
    return rows


def state():
    qs = questions()
    return {"sub": None, "subtitle": ARGS.subtitle,
            "gpu": gpu(), "ram": ram(), "progress": progress(),
            "results": results(), "questions": qs[-30:],
            "question_count": len(qs),
            "question_ok": sum(1 for q in qs if q["ok"]),
            "finished": False}


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):  # noqa: N802
        if self.path.startswith("/api/state"):
            body, ctype = json.dumps(state(), ensure_ascii=False).encode(), "application/json"
        elif self.path in ("/", "/index.html"):
            body = PAGE.replace("__TITLE__", ARGS.title).encode()
            ctype = "text/html; charset=utf-8"
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *a):
        pass


def main():
    global ARGS
    ap = argparse.ArgumentParser()
    ap.add_argument("--results", default="benchmarks/results/summary.json")
    ap.add_argument("--server-log", default=None, help="llama-server .err log (live prefill progress)")
    ap.add_argument("--client-log", default=None, help="benchmark client stderr (per-question lines)")
    ap.add_argument("--total-tokens", type=int, default=1046467)
    ap.add_argument("--port", type=int, default=8770)
    ap.add_argument("--title", default="Ledger reproduction")
    ap.add_argument("--subtitle", default="")
    ARGS = ap.parse_args()
    srv = ThreadingHTTPServer(("127.0.0.1", ARGS.port), Handler)
    print(f"dashboard: http://127.0.0.1:{ARGS.port}/")
    srv.serve_forever()


if __name__ == "__main__":
    main()
