# basalt-ledger-kv-cpp-rtx40

**A zero-dependency C++ implementation and full reproduction of
[Basalt-Ledger-KV](https://github.com/bishikira/Basalt-Ledger-KV) — running on an RTX 40-series (Ada) GPU.**

```
tags: #basalt-ledger-kv  #kv-cache  #long-context  #retrieval  #reproduction
      #cpp  #zero-dependency  #rtx-40-series  #ada  #sm-89
      #llama-cpp  #qwen4  #benchmark
```

The upstream experiment needs a **Blackwell** GPU (`sm_120`) and NVFP4 kernels.
This repo shows the same conclusions reproduce on **Ada (`sm_89`)** by swapping
the engine to llama.cpp and serving the same model as Q4_K_M.

---

## TL;DR

Putting a 1M-token journal into the KV cache is **slower, far more expensive,
and less accurate** than indexing it on the CPU and reading back only the
matched lines:

| | 1M full KV | 1M readback |
|---|---|---|
| preparation | **108 min** prefill (1,046,467 tokens) | **0.5 s** index |
| decode | **0.83 tok/s** | **~27 tok/s** |
| per question | 12.4 s | 1.2 s |
| correct | **51/80 (64%)** | **80/80 (100%)** |

## Results (all produced by the C++ implementation)

| arm | this repo | paper |
|---|---|---|
| 128K full KV | **78/80** (single 63/64, four 15/16) | 78/80 |
| 128K readback | **79/80** (single 64/64, four 15/16) | 79/80 |
| 1M readback | **80/80** | 80/80 |
| 4M readback | **80/80** | 80/80 |
| 1M full KV | **51/80** (single 49/64, four 2/16) | 52/80 |

Five arms, four exact, one off by a single question — with a different engine
(llama.cpp + Q4_K_M vs Basalt + NVFP4) and a different KV precision (q8_0 vs
INT8).

## Hardware

| | |
|---|---|
| GPU | NVIDIA RTX 4070 Ti SUPER 16 GB (**Ada, sm_89**) |
| CPU | AMD Ryzen 7 7840U (8C/16T) |
| RAM | 60 GB |
| Model | Qwen4-35B-A3B UD-Q4_K_M (32.77 GB, 2 shards), native 1M context |
| Engine | llama.cpp `b13171` |

## Why this runs on RTX 40 series

| | upstream | this repo |
|---|---|---|
| GPU requirement | Blackwell (compute capability 12.0) | **Ada (8.9) is enough** |
| engine | Basalt | llama.cpp |
| weights | NVFP4, 34.4 GB `.basalt` | Q4_K_M GGUF, 32.8 GB |
| KV | INT8 | q8_0 |

The conclusions do not depend on the engine, only the absolute latencies do.

## Repository layout

```
cpp/        zero-dependency C++ implementation (Windows x64, static CRT, 249 KB)
  ledger.cpp        mmap index, retrieval, SHA-256, minimal HTTP client, benchmark driver
  CMakeLists.txt    portable build (MSVC / MinGW)
  build-msvc.bat    one-liner build
tools/      read-only dashboard (HTML, no writes)
benchmarks/ reference Python client + result JSON
docs/       reproduction notes and traps
```

## Quick start

### Build

```bat
cpp\build-msvc.bat
```

or

```bat
cmake -S cpp -B cpp\build
cmake --build cpp\build --config Release
```

### Use it as a lookup tool

```bat
ledger.exe stats    journal.txt
ledger.exe key      journal.txt acct-77d1-42
ledger.exe question journal.txt "What seven-digit code was recorded for acct-77d1-42?"
ledger.exe verify   journal.txt
```

### Run the benchmark

```bat
ledger.exe ask       journal.txt "…"  127.0.0.1:11440 48
ledger.exe bench     journal.txt cases.json 127.0.0.1:11440   :: readback arm
ledger.exe benchfull journal.txt cases.json 127.0.0.1:11440   :: full-KV arm
```

The journal and `cases.json` come from the upstream `recall.prepare` step; see
[docs/REPRODUCTION.md](docs/REPRODUCTION.md).

## Fidelity

- Prompts are **token-identical** to the paper: the upstream `validate()`
  re-checks the prefix digest and all 320 short-prompt digests on every run.
- Grading uses the upstream `recall.run.grade()`.
- The C++ index reproduces the Python reference exactly: every
  `(key, count, last line)` row for all four journals hashes identically.
- The C++ token path matches the pinned tokenizer with **0 mismatches**.

## Design notes

| choice | why |
|---|---|
| mmap instead of read | the 13 MB journal is never copied; RSS stays at ~23 MB |
| `string_view` keys | the inverted index points into the mapped file |
| head as 68 token IDs | concatenating text merges newlines at the seam and loses one token |
| no tokenizer in the binary | the body is tokenized by `llama-server /tokenize`, keeping the binary at 249 KB |
| binary stdout | Windows text mode would turn `\n` into `\r\n` and break hash comparisons |

## Limitations

- Windows x64 only (Win32 mmap + Winsock).
- The 1M full-KV arm needs ~2 hours of prefill on this hardware; it is not a
  routine workload.
- The upstream GPU path (Basalt + NVFP4) cannot run on Ada and is not reproduced.
- Wall-clock numbers are not comparable to the paper's A100 measurements.

## License

Apache-2.0. This is a port of the upstream `recall/restore.py` and reuses its
prompt protocol and grader; see [NOTICE](NOTICE) for attribution.
