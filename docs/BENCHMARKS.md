# Benchmarks

`bench/bench.c` (`bzon_bench`) measures encoding and decoding throughput and random-access latency, and compares each with JSON. It generates its datasets deterministically, so runs are comparable across machines and versions.

## Running

```sh
cmake -B build-rel -DCMAKE_BUILD_TYPE=Release
cmake --build build-rel
build-rel/bench/bzon_bench            # about a minute
```

| Option | |
|---|---|
| `--only records,series` | run some datasets only (`records`, `bios`, `series`, `assets`) |
| `--scale F` | multiply every dataset's size by F (default 1: 8 to 12 MB of JSON each) |
| `--time SEC`, `--reps N` | each measurement is the best of N repetitions (default 5) of at least SEC seconds (default 0.1) |
| `--markdown` | print Markdown tables, as below |
| `--save DIR` | also write each dataset as `DIR/NAME.json`, `NAME.bzon` and `NAME.z.bzon`, to compare other JSON libraries on the same data |
| `--quick` | tiny data and timings: a smoke test, not a measurement |

`BZON_BUILD_BENCHMARKS` (default `ON` for a top-level build) builds it; it needs `BZON_BUILD_TOOLS`, because it embeds its almanacs with `bzon_add_almanac`. Test builds run `bzon_bench --quick` as the `bench_smoke` test. It prints a warning if it was built with assertions on.

The almanacs live in `bench/almanacs/`; `records` and `bios` started as copies of the ones in `samples/` and are kept apart from them, so results stay comparable when the samples change.

Before timing, each dataset is checked: decoding each container and encoding the result again must give the same bytes, and lookups through cursors must find the same values as lookups in the parsed JSON.

## Datasets

| Name | Data | Almanac | Lookup target |
|---|---|---|---|
| `records` | 12,000 nested employee records: many short strings, optional objects, small arrays | `bench/almanacs/records.almanac.json` | `/i/employee/department/name` |
| `bios` | 30,000 flat records: ~200-byte text, an enum, an f32 | `bench/almanacs/bios.almanac.json` | `/i/bio` |
| `series` | 64 channels × 16,384 f32 samples with four decimals (research data) | `bench/almanacs/series.almanac.json` | `/channels/c/samples/i` |
| `assets` | 400 textures, meshes and sounds of 4–64 KiB, with metadata (game data). In JSON the payloads are base64 | `bench/almanacs/assets.almanac.json` (`data` is a `compress` blob) | `/i/data`, copied out |

`i`, `c` and the sample index are random; each lookup reads the value as an application would: a string's bytes, a number, or a blob copied into a buffer (inflated if it is stored compressed).

## What the rows mean

- **JSON** is libbzon's own JSON parser and writer: JSON text to a tree of values and back. It is a reasonable DOM parser (250 MB/s–1 GB/s here), but not the fastest there is: SIMD parsers such as simdjson or yyjson parse several times faster. To compare those, run them on the files `--save` writes.
- **time** is per operation: the best of the repetitions.
- **JSON MB/s** is the size of the compact JSON text divided by the time, for every row. Rows therefore compare directly, whatever their input.
- **vs JSON** is the speed-up over the JSON row of the same table: parsing for reading, writing for writing, and parse + lookup or tree lookup for random access. Above 1 is faster than JSON.
- **first value** opens the file (or parses the JSON) and then reads one value: the cost of the first access to a file that was just loaded into memory.
- **next value** reads another value from an open reader (or an already parsed tree).
- **open (no validation)** checks the header and the root only; **with full validation** checks every byte (SPEC §10), including inflating every compressed value; **-z: open** inflates the whole data section.
- **open + visit every value** walks every value with cursors and reads it, with no validation at open.
- **assets**: the JSON parse row also decodes every base64 payload, because bzon hands out bytes.

## Results

Apple M6, Apple clang 21 (`-O3`), zlib 1.2.12, macOS; the library built as a static Release library with default options.

### records: 12000 nested employee records

Sizes: JSON 10.8 MB, JSON+zlib 1404.2 KB, bzon 5849.9 KB (54%), bzon -z 1706.3 KB (16%).

| read the whole document | time | JSON MB/s | vs JSON |
|---|--:|--:|--:|
| JSON text -> tree (parse) | 21.86 ms | 492 MB/s | 1.00x |
| bzon -> tree (decode, validates) | 13.30 ms | 809 MB/s | 1.64x |
| bzon -z -> tree | 17.17 ms | 627 MB/s | 1.27x |
| bzon: open + visit every value (cursors) | 6.96 ms | 1546 MB/s | 3.14x |
| bzon: open with full validation | 4.76 ms | 2262 MB/s | 4.59x |
| bzon -z: open (inflates) | 3.86 ms | 2790 MB/s | 5.67x |
| bzon: open (no validation) | 15 ns |  |  |

| write the whole document | time | JSON MB/s | vs JSON |
|---|--:|--:|--:|
| tree -> JSON text | 17.35 ms | 621 MB/s | 1.00x |
| tree -> bzon (encode) | 13.19 ms | 816 MB/s | 1.31x |
| tree -> bzon -z | 128.12 ms | 84 MB/s | 0.14x |
| JSON text -> bzon (parse + encode) | 35.82 ms | 300 MB/s |  |
| bzon -> JSON text (decode_json) | 21.18 ms | 508 MB/s |  |

| random access: /i/employee/department/name (string) | time |  | vs JSON |
|---|--:|--:|--:|
| first value, JSON: parse + lookup | 21.90 ms |  | 1.00x |
| first value, bzon: open + lookup | 64 ns |  | 343941x |
| first value, bzon: validated open + lookup | 4.86 ms |  | 4.51x |
| first value, bzon -z: open + lookup | 3.85 ms |  | 5.69x |
| next value, JSON tree lookup (parsed) | 26 ns |  | 1.00x |
| next value, bzon cursor_path | 51 ns |  | 0.50x |
| next value, bzon cursor_key chain | 45 ns |  | 0.57x |
| next value, bzon cursor_key_id chain | 35 ns |  | 0.73x |

### bios: 30000 flat records with text, an enum and an f32

Sizes: JSON 8684.4 KB, JSON+zlib 857.6 KB, bzon 7280.0 KB (84%), bzon -z 1006.5 KB (12%).

| read the whole document | time | JSON MB/s | vs JSON |
|---|--:|--:|--:|
| JSON text -> tree (parse) | 8.52 ms | 1020 MB/s | 1.00x |
| bzon -> tree (decode, validates) | 4.01 ms | 2165 MB/s | 2.12x |
| bzon -z -> tree | 6.27 ms | 1385 MB/s | 1.36x |
| bzon: open + visit every value (cursors) | 1.69 ms | 5140 MB/s | 5.04x |
| bzon: open with full validation | 1.51 ms | 5755 MB/s | 5.64x |
| bzon -z: open (inflates) | 2.33 ms | 3724 MB/s | 3.65x |
| bzon: open (no validation) | 15 ns |  |  |

| write the whole document | time | JSON MB/s | vs JSON |
|---|--:|--:|--:|
| tree -> JSON text | 14.31 ms | 607 MB/s | 1.00x |
| tree -> bzon (encode) | 4.34 ms | 2002 MB/s | 3.30x |
| tree -> bzon -z | 39.71 ms | 219 MB/s | 0.36x |
| JSON text -> bzon (parse + encode) | 12.91 ms | 673 MB/s |  |
| bzon -> JSON text (decode_json) | 12.99 ms | 668 MB/s |  |

| random access: /i/bio (string, ~200 bytes) | time |  | vs JSON |
|---|--:|--:|--:|
| first value, JSON: parse + lookup | 8.54 ms |  | 1.00x |
| first value, bzon: open + lookup | 44 ns |  | 195056x |
| first value, bzon: validated open + lookup | 1.51 ms |  | 5.64x |
| first value, bzon -z: open + lookup | 2.32 ms |  | 3.68x |
| next value, JSON tree lookup (parsed) | 11 ns |  | 1.00x |
| next value, bzon cursor_path | 29 ns |  | 0.37x |
| next value, bzon cursor_key chain | 23 ns |  | 0.46x |
| next value, bzon cursor_key_id chain | 21 ns |  | 0.53x |

### series: 64 channels x 16384 f32 samples

Sizes: JSON 7751.1 KB, JSON+zlib 2541.3 KB, bzon 4196.4 KB (54%), bzon -z 3168.3 KB (41%).

| read the whole document | time | JSON MB/s | vs JSON |
|---|--:|--:|--:|
| JSON text -> tree (parse) | 30.48 ms | 254 MB/s | 1.00x |
| bzon -> tree (decode, validates) | 8.90 ms | 871 MB/s | 3.43x |
| bzon -z -> tree | 15.12 ms | 513 MB/s | 2.02x |
| bzon: open + visit every value (cursors) | 7.65 ms | 1013 MB/s | 3.98x |
| bzon: open with full validation | 4.46 ms | 1737 MB/s | 6.83x |
| bzon -z: open (inflates) | 6.27 ms | 1237 MB/s | 4.87x |
| bzon: open (no validation) | 13 ns |  |  |

| write the whole document | time | JSON MB/s | vs JSON |
|---|--:|--:|--:|
| tree -> JSON text | 194.18 ms | 40 MB/s | 1.00x |
| tree -> bzon (encode) | 7.04 ms | 1101 MB/s | 27.6x |
| tree -> bzon -z | 88.39 ms | 88 MB/s | 2.20x |
| JSON text -> bzon (parse + encode) | 37.55 ms | 206 MB/s |  |
| bzon -> JSON text (decode_json) | 104.76 ms | 74 MB/s |  |

| random access: /channels/c/samples/i (f32) | time |  | vs JSON |
|---|--:|--:|--:|
| first value, JSON: parse + lookup | 30.54 ms |  | 1.00x |
| first value, bzon: open + lookup | 72 ns |  | 424145x |
| first value, bzon: validated open + lookup | 4.53 ms |  | 6.74x |
| first value, bzon -z: open + lookup | 6.28 ms |  | 4.87x |
| next value, JSON tree lookup (parsed) | 18 ns |  | 1.00x |
| next value, bzon cursor_path | 59 ns |  | 0.30x |
| next value, bzon cursor_key chain | 55 ns |  | 0.33x |
| next value, bzon cursor_key_id chain | 47 ns |  | 0.38x |

### assets: 400 binary assets (textures, meshes, sounds)

Sizes: JSON 11.8 MB, JSON+zlib 8649.1 KB, bzon 7989.9 KB (68%), bzon -z 8066.1 KB (68%), bzon without value compression 8843.6 KB (75%).

| read the whole document | time | JSON MB/s | vs JSON |
|---|--:|--:|--:|
| JSON text -> tree, base64 decoded | 50.36 ms | 234 MB/s | 1.00x |
| bzon -> tree (decode, validates) | 14.59 ms | 808 MB/s | 3.45x |
| bzon -z -> tree | 13.95 ms | 846 MB/s | 3.61x |
| bzon: open + visit every value (cursors) | 14.31 ms | 824 MB/s | 3.52x |
| bzon: open with full validation | 14.56 ms | 810 MB/s | 3.46x |
| bzon -z: open (inflates) | 13.71 ms | 861 MB/s | 3.67x |
| bzon: open (no validation) | 15 ns |  |  |

| write the whole document | time | JSON MB/s | vs JSON |
|---|--:|--:|--:|
| tree -> JSON text | 2.50 ms | 4723 MB/s | 1.00x |
| tree -> bzon (encode) | 117.82 ms | 100 MB/s | 0.02x |
| tree -> bzon -z | 158.43 ms | 74 MB/s | 0.02x |
| tree -> bzon, values stored | 346.15 us | 34080 MB/s | 7.22x |
| JSON text -> bzon (parse + encode) | 206.74 ms | 57 MB/s |  |
| bzon -> JSON text (decode_json) | 17.26 ms | 683 MB/s |  |

| random access: /i/data (blob, 4-64 KiB, copied out) | time |  | vs JSON |
|---|--:|--:|--:|
| first value, JSON: parse + lookup | 4.20 ms |  | 1.00x |
| first value, bzon: open + lookup | 36.23 us |  | 116x |
| first value, bzon: validated open + lookup | 14.54 ms |  | 0.29x |
| first value, bzon -z: open + lookup | 13.69 ms |  | 0.31x |
| next value, JSON tree lookup (parsed) | 119.07 us |  | 1.00x |
| next value, bzon cursor_path | 36.26 us |  | 3.28x |
| next value, bzon cursor_key chain | 36.21 us |  | 3.29x |
| next value, bzon cursor_key_id chain | 36.10 us |  | 3.30x |
| next value, bzon key_id chain, values stored | 293 ns |  | 407x |

## Reading the results

- **Opening a file costs nothing.** `bzon_reader_open` without validation takes 13–15 ns whatever the file's size. The first string or number of a 10 MB file is ready in 44–72 ns, where parsing the same JSON to read it takes 8–30 ms: five orders of magnitude more. A compressed blob first needs inflating (36 µs for `assets`), still 100× faster than the JSON.
- **Reading everything is also faster.** Visiting every value with cursors is 3–5× faster than parsing the JSON, and decoding to a value tree 1.6–3.5×. Full validation of 10 MB takes 1.5–5 ms.
- **Repeated lookups cost about twice a parsed tree's.** A cursor lookup takes 21–59 ns, against 11–26 ns in a tree that was already built (a lookup by key id is the fastest). Cursors never build that tree, so this is the price of not parsing; it is still a few tens of nanoseconds.
- **Compress blobs only when it pays.** In `assets`, compressing the payloads (`compress` fields) saves 10% of the size, but each read must inflate: 36 µs instead of 0.3 µs. Validating at open inflates every compressed value too (14.5 ms here), so for large blob files built by your own pipeline, open without `validate` (with `verify_checksum` if the storage may corrupt data). Whole-file compression (`-z`) has the same cost once at open.
- **Writing.** Encoding is 1.3–3.3× faster than writing JSON, and 28× for floating-point data, where JSON has to format every number. With zlib, deflate dominates: 74–220 MB/s for `-z`, and 100 MB/s for `assets`, whose payloads are deflated one by one (stored, they encode at 7× the speed of JSON).
- **Size.** Uncompressed BZON is 54–84% of the compact JSON. With `-z`, text and numbers shrink to 12–41%; zlib-compressed JSON is 15–20% smaller still, because zlib removes repeated key names almost for free, but it needs inflating *and* parsing before any read. For `assets`, BZON is smaller than JSON with zlib, which cannot undo base64's expansion.

## Known slow spots

- **Floating-point numbers to text.** `bzon_json_write` and `bzon_decode_json` format floats with `snprintf` and check them with `strtod`, which gives 40–75 MB/s on `series`. A dedicated shortest-float algorithm (Ryu or similar) would be several times faster.
- **Parsing JSON numbers** goes through `strtod` (250 MB/s on `series`).
- **Encoding many short strings** (`records`) spends its time on per-value work: member lookup by name and UTF-8 validation.
