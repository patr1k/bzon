# Fuzzing

Six fuzz targets cover every way untrusted input enters the library. Each one also
checks invariants, so a wrong answer is caught as well as a crash:

| Target | Input | Checks |
|---|---|---|
| `fuzz_decode` | selector byte + container | Validation at open reports exactly what `bzon_decode` reports (status, message, path, offset). `bzon_decode_json` agrees with `bzon_decode` + `bzon_json_write`. A decoded tree re-encodes, decodes to the same JSON, and re-encodes to the same bytes. |
| `fuzz_reader` | selector byte + container | Lazy cursors on unvalidated data: every accessor, iteration, lookups by name, id, index, map key (as text and as a number) and path. Once the container passes validation, no cursor call reports a malformed container, lookups agree with iteration, and map entries are in key order. |
| `fuzz_encode` | selector byte + JSON | Whatever encodes decodes (UTF-8 checked). Encoding the decoded JSON gives the same bytes. |
| `fuzz_almanac_json` | JSON almanac | Round trips through JSON (compact and pretty), `.bzal` (loaded as untrusted) and a C description all give the same block. |
| `fuzz_bzal` | `.bzal` file | What loads saves back to the same bytes, and its JSON form compiles to the same almanac. |
| `fuzz_json_parse` | JSON | Parse, write, parse, write is a fixed point, compact and pretty. |

`fuzz_decode`, `fuzz_reader` and `fuzz_bzal` run every input twice: as given, and with
its CRC-32 recomputed. Without the second run, almost every mutation would only test
the checksum.

The selector byte's low three bits pick one of seven almanacs: the two samples, the scene
graph from SPEC §4.7, `almanacs/features.almanac.json` (every scalar type and array
layout), `almanacs/wide.almanac.json` (2-byte key ids),
`tests/data/atlas.almanac.json` (maps in every layout) and
`tests/data/registry.almanac.json` (maps with integer and enum keys). The others are
target-specific flags, described at the top of each target.

## Running

Ordinary test builds already run each target over a generated seed corpus plus 3000
mutations (`ctest -R fuzz`). For real fuzzing, use a separate build:

```sh
cmake -S . -B build-fuzz -G Ninja -DBZON_BUILD_FUZZERS=ON -DBZON_SANITIZE=ON \
      -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-fuzz
cd build-fuzz/fuzz
./fuzz_make_corpus ../.. corpus          # seed corpora, one directory per target
mkdir -p new && ./fuzz_decode -max_total_time=600 -save=new corpus/container
```

`fuzz_decode` and `fuzz_reader` use `corpus/container`; the others use the directory
named after them.

**Engines.** With a compiler that has libFuzzer (LLVM clang on Linux, for example) the
targets are ordinary libFuzzer binaries, with all their options. Otherwise, as with
Apple clang, they link `driver.c`. That is a small fuzzer of its own, coverage-guided
through `-fsanitize-coverage=trace-pc-guard`. It accepts the subset of libFuzzer's
command line shown above (`-runs`, `-seed`, `-max_len`, `-max_total_time`, plus
`-save=DIR` for new inputs).

**Crashes.** A crash, sanitizer report or failed invariant writes the input to
`crash-<run>` in the current directory. To reproduce it, run the target on that file.
