"""Reference client: run the Ledger recall experiment against a llama.cpp server.

This is the Python counterpart of `ledger bench` / `ledger benchfull`. It reuses
the *upstream* prompt assembly so the prompts are token-identical to the paper:

    --upstream  path to a checkout of bishikira/Basalt-Ledger-KV
    --data      directory with the generated sets (128k/1m/1m-b/4m)
    --arm       readback | full | both

The upstream modules `bench.inputs`, `recall.prepare`, `recall.restore` and
`recall.run` must be importable, and `recall.validate()` re-checks the pinned
token fingerprints on every run.

Example:
    python benchmarks/repro_ledger.py --upstream ../Basalt-Ledger-KV \
        --set 128k --arm both --url http://127.0.0.1:11440
"""

import argparse
import http.client
import json
import sys
import time
from pathlib import Path
from urllib.parse import urlparse

CONN = None
PARSED = None


def connect():
    global CONN
    CONN = http.client.HTTPConnection(PARSED.hostname or "127.0.0.1",
                                      PARSED.port or 80, timeout=7200)
    return CONN


def complete(url, ids, n_predict, cache_prompt):
    """POST /completion with a token-id array; reconnect and retry on failure."""
    global CONN, PARSED
    if PARSED is None:
        PARSED = urlparse(url)
        connect()
    payload = json.dumps({"prompt": ids, "n_predict": n_predict, "temperature": 0.0,
                          "top_k": 1, "cache_prompt": cache_prompt,
                          "stream": False}).encode()
    last = None
    for attempt in range(6):
        try:
            if CONN is None:
                connect()
            t0 = time.perf_counter()
            CONN.request("POST", "/completion", body=payload,
                         headers={"Content-Type": "application/json"})
            resp = CONN.getresponse()
            raw = resp.read()
            if resp.status != 200:
                raise IOError(f"HTTP {resp.status}: {raw[:200]}")
            return json.loads(raw).get("content", ""), (time.perf_counter() - t0) * 1000.0
        except Exception as exc:  # noqa: BLE001
            last = exc
            try:
                if CONN:
                    CONN.close()
            except Exception:
                pass
            CONN = None
            time.sleep(1.0 + attempt)
    raise RuntimeError(f"completion failed: {last}")


def run(args):
    sys.path.insert(0, str(Path(args.upstream).resolve()))
    from bench.inputs import Tokenizer
    from recall.prepare import END, LOOKUP, header, short_ids, validate
    from recall.restore import Archive
    from recall.run import LIMIT, grade

    tok = Tokenizer(Path(args.tokenizer))
    path = Path(args.data) / args.set
    cases, prefix = validate(tok, path, args.set)
    head = header(tok)
    sep = tok.encode(LOOKUP)[0]

    results = []
    summary = {"set": args.set, "questions": len(cases), "url": args.url}

    def flush():
        out = Path(args.out) if args.out else Path(f"repro_{args.set}.json")
        out.write_text(json.dumps({"summary": summary, "results": results},
                                  indent=2, ensure_ascii=False), encoding="utf-8")

    if args.arm in ("both", "full") and prefix is not None:
        summary["prefix_tokens"] = len(prefix)
        t0 = time.perf_counter()
        complete(args.url, prefix + [sep], 1, True)
        summary["prefill_ms"] = round((time.perf_counter() - t0) * 1000.0, 1)
        for i, row in enumerate(cases):
            suffix = tok.encode(LOOKUP + row["question"] + END)
            reply, ms = complete(args.url, prefix + suffix[1:], LIMIT, True)
            ok, em = grade(reply.strip(), [t["value"] for t in row["targets"]])
            results.append(dict(arm="full", id=row["id"], category=row["category"],
                                ok=int(ok), em=int(em), ms=round(ms, 1), reply=reply.strip()))
            if (i + 1) % 10 == 0:
                print(f"  full {i+1}/{len(cases)}", flush=True)
                flush()

    if args.arm in ("both", "readback"):
        with Archive(path / "journal.txt") as archive:
            t0 = time.perf_counter()
            first_ids = short_ids(tok, head, archive, cases[0]["question"])
            summary["index_ms"] = round((time.perf_counter() - t0) * 1000.0, 1)
            summary["short_prompt_tokens"] = len(first_ids)
            for i, row in enumerate(cases):
                ids = short_ids(tok, head, archive, row["question"])
                reply, ms = complete(args.url, ids, LIMIT, False)
                ok, em = grade(reply.strip(), [t["value"] for t in row["targets"]])
                results.append(dict(arm="readback", id=row["id"], category=row["category"],
                                    ok=int(ok), em=int(em), ms=round(ms, 1), reply=reply.strip()))
                if (i + 1) % 10 == 0:
                    print(f"  readback {i+1}/{len(cases)}", flush=True)
                    flush()

    for arm in ("full", "readback"):
        for cat in ("single", "four"):
            sub = [r for r in results if r["arm"] == arm and r["category"] == cat]
            if sub:
                summary[f"{arm}_{cat}"] = dict(ok=sum(r["ok"] for r in sub), n=len(sub),
                                               em=sum(r["em"] for r in sub))
    for arm in ("full", "readback"):
        sub = [r for r in results if r["arm"] == arm]
        if sub:
            summary[f"{arm}_total"] = f"{sum(r['ok'] for r in sub)}/{len(sub)}"
    flush()
    print(json.dumps(summary, indent=2, ensure_ascii=False))


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--set", required=True, choices=["128k", "1m", "1m-b", "4m"])
    ap.add_argument("--arm", default="both", choices=["both", "full", "readback"])
    ap.add_argument("--url", default="http://127.0.0.1:11440")
    ap.add_argument("--upstream", required=True, help="checkout of Basalt-Ledger-KV")
    ap.add_argument("--data", default="work/recall-input")
    ap.add_argument("--tokenizer", default="tokenizer-compat")
    ap.add_argument("--out", default=None)
    run(ap.parse_args())
