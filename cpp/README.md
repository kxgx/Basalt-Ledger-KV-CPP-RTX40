# ledger.cpp

Zero-dependency C++17 implementation of the journal lookup, plus the benchmark
driver used for the results in the top-level README.

## Build

```bat
build-msvc.bat
```

or with CMake:

```bat
cmake -S . -B build
cmake --build build --config Release
```

The binary is ~250 KB, statically linked against the CRT, and depends only on
`kernel32`/`ws2_32`/`user32` (all shipped with Windows).

## Commands

| command | what it does |
|---|---|
| `ledger stats <journal>` | sha256, line count, key count, byte size |
| `ledger key <journal> <key> [first\|last\|all]` | print the matching line(s) |
| `ledger line <journal> <n>` | print line `n` (1-based) |
| `ledger question <journal> <text>` | resolve compound IDs in a question to their last matching lines |
| `ledger verify <journal>` | rebuild the journal from its line ranges and compare sha256 |
| `ledger dump <journal>` | `key\tcount\tlast_line` rows, sorted (used for parity tests) |
| `ledger ask <journal> <q> [host:port] [max_tokens]` | one full round trip against llama-server |
| `ledger bench <journal> <cases.json> [host:port] [limit]` | readback arm over all cases |
| `ledger benchfull <journal> <cases.json> [host:port] [limit]` | full-KV arm, prefix cached |

## How the prompt is built

```
prompt = 68 constant head token IDs            (system + "Tool journal follows.")
       + tokenize(body)                        (via llama-server /tokenize)
body   = "\n\nLookup request\n" + question
       + "\n\nLatest matching records in request order:\n" + evidence
       + "\n\nAnswer only:" + "<|im_end|>\n<|im_start|>assistant\n<think></think>"
```

The head is kept as token IDs because concatenating it as text merges the
newlines at the seam and drops one token.

## Parity with the Python reference

`ledger dump` emits exactly `key\tcount\tlast_line`. Hashing that output for all
four journals reproduces the Python reference byte for byte. The tokenization
used by `bench` was checked against the pinned `tokenizer.json`: zero
mismatches.
