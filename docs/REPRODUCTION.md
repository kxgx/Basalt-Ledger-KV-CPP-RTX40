# Reproduction notes

Everything needed to re-run the experiment, plus the traps that cost the most
time while doing it.

## 1. What is being reproduced

[Basalt-Ledger-KV](https://github.com/bishikira/Basalt-Ledger-KV) compares two
ways of answering questions over a very long, immutable journal:

| arm | how | memory |
|---|---|---|
| **full KV** | put the whole journal in the context; reuse the KV across questions | grows with the journal |
| **readback** | keep the journal on disk, index it by compound ID on the CPU, send only the matched lines | constant, ~100 MB |

The journal is synthetic: 64 single-key and 16 four-key questions per set
(`128k`, `1m`, `1m-b`, `4m`). Answers are seven-digit codes; grading is exact.

## 2. Pinned inputs

The upstream repository pins every artifact; `recall.prepare.validate()` refuses
to run if anything differs:

| item | value |
|---|---|
| tokenizer | `Qwen/Qwen4-35B-A3B@c93e56b88723044caa5fb44d752795e41f7a0cc8`, `tokenizer-compat/` |
| `tokenizer.json` sha256 | `acfb8b5f1aefe5b6705cb33f4bd82e0525efcd6c26658f26a15397696983262e` |
| `chat_template.jinja` sha256 | `33d8fe1cbc49b3320af4afe54b00b9cb14dbf26745e2284fa601bbf46eb958e0` |
| journal hashes | `128k bd7d001c…`, `1m dd3e9787…`, `1m-b f974e5d6…`, `4m 7de82b7f…` |

> **Trap:** take `chat_template.jinja` from the **pinned commit**, not `master`.
> The master version hashes to `fa5c7fb0…`, and every prompt fingerprint check
> then fails.

## 3. Steps

### 3.1 CPU-side verification (no model, no GPU)

```bash
python -m unittest recall.test_recall                  # 12 tests
python -m unittest discover -s tests                   # 17 tests
python scripts/verify_results.py                       # mapped_mib=[1510,506,326], 66.49%
python scripts/check_assets.py --tokenizer tokenizer-compat
python recall/results/verify.py
python recall/agent_perf/verify.py
python -m recall.timing
python speed/verify.py
python -m bench check --tokenizer tokenizer-compat      # 12/12 hash sets
```

Expected: every check matches the numbers printed in `AGENTS.md`.

### 3.2 Rebuild the journals

```bash
python -m recall.prepare --tokenizer tokenizer-compat --out work/recall-input
# OK 128k  tokens=131072  ...
# OK 1m    tokens=1046400 ...
# OK 1m-b  tokens=1046400 ...
# OK 4m    tokens=4194304 ...
```

### 3.3 Verify byte-exact recovery

```bash
python -m recall.restore work/recall-input/4m/journal.txt --verify
python -m recall.restore work/recall-input/4m/journal.txt --line 64113
python -m recall.restore work/recall-input/4m/journal.txt --key ash-r415-upper
```

Line 64,113 and the key lookup must return the same record containing `1795664`.

### 3.4 Serve the model

The upstream GPU path (Basalt + NVFP4) needs a **Blackwell** GPU. On Ada, serve
the same model with llama.cpp instead:

```bash
llama-server -m Qwen4-35B-A3B-UD-Q4_K_M-00001-of-00002.gguf \
  --alias qwen4-35b-a3b -c 1050624 --fit on -fa on \
  -ctk q8_0 -ctv q8_0 --load-mode none --jinja -np 1 -t 8 \
  --host 127.0.0.1 --port 11440
```

`-c 139264` is enough for the 128K set; the 1M set needs the full context.

### 3.5 Run the experiment

```bash
ledger bench      <journal> cases.json 127.0.0.1:11440    # readback arm
ledger benchfull  <journal> cases.json 127.0.0.1:11440    # full-KV arm
```

or with the Python reference client:

```bash
python benchmarks/repro_ledger.py --upstream ../Basalt-Ledger-KV \
    --set 128k --arm both --url http://127.0.0.1:11440
```

## 4. Traps (all hit and fixed)

1. **Windows text mode.** `printf("\n")` becomes `\r\n` when redirected, so a
   dump compared against the Python reference hashes differently. Fix:
   `_setmode(_fileno(stdout), _O_BINARY)`.
2. **BPE merges at the head/body seam.** Concatenating the system-prompt text
   and the body as one string loses one token (146 → 145) because the newlines
   merge. Fix: keep the head as **68 constant token IDs** and tokenize the body
   separately.
3. **`--n-cpu-moe` guessing.** Hand-picking layer counts overflows VRAM and
   silently falls back to shared memory (13 tok/s instead of 28). Use
   `--fit on`.
4. **Port range 8001–8100** is reserved by Hyper-V on Windows; binding fails
   there. Use 11435+.
5. **Tokenizer version drift.** The upstream bench pins `tokenizers==0.23.2`;
   a newer/older major version changes tokenization. Pin it.

## 5. Fidelity arguments

- `recall.prepare.validate()` re-checks the prefix token digest and the digests
  of all 320 short prompts on every run. If they pass, the prompts are
  **token-identical** to the paper's.
- The grader is the upstream `recall.run.grade()`.
- The C++ index was compared against the Python reference by dumping every
  `(key, hit count, last line)` row for all four journals: **identical SHA-256**.
- The C++ token path was checked against the pinned tokenizer: **0 mismatches**.

## 6. Known differences

- Engine and precision differ from the paper (llama.cpp + Q4_K_M vs Basalt +
  NVFP4), so a ±1 question difference is expected. Only the 1M full-KV arm
  differs (51 vs 52).
- Wall-clock numbers are not comparable to the paper's A100 measurements.
- Generated-token fingerprints (`recall/generations.json`) require the original
  NVFP4 weights and are not compared here.
