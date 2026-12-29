# Changelog

Notable changes to libbzon. Versions follow [Semantic Versioning](https://semver.org);
[docs/API.md](docs/API.md#versions-and-compatibility) says what that covers. The format
version in container headers is separate, and is noted here when it changes.

## 1.0.0 (2026-12-29)

First stable release. The library and the format are the same as in 1.0.0-rc4; only the
version changed. The format version is `0x01`, and the API is stable within 1.x. The
sections below list what each release candidate changed.

- `BZON_VERSION_PRERELEASE` is `""`, and `bzon_version()` gives `"1.0.0"`.
- Generated headers name `bzonc 1.0.0` in their first line. `BZON_ALMANAC_LAYOUT_VERSION`
  is still 4, so files generated with rc4 keep working.

## 1.0.0-rc4 (2026-12-28)

Fourth release candidate: maps can have integer and enum keys.

### Format

- A map's `keys` schema gives the type of its keys: `string` (the default), an integer
  type or an enum, directly or through `$ref` (SPEC §6.6). Integer and enum keys are a
  packed column of fixed-size values with no key table, sorted by value, or by index
  for an enum.
- In JSON and in JSON pointers such a key is text: an integer in plain decimal, an enum
  value's name. The encoder rejects any other spelling of a number (`"007"`, `"+7"`),
  so two texts never name one key.
- The schema fingerprint of a map covers its key type. Maps with string keys keep the
  fingerprints and the bytes that rc3 gave them; the format version stays `0x01`.

### Added

- `bzon_schema.keys`.
- `bzon_cursor_map_get_int()` and `bzon_cursor_map_get_uint()`, lookups by number.
  `bzon_cursor_map_get()`, `bzon_cursor_key()` and `bzon_cursor_path()` take the text
  form of an integer or enum key.
- `bzon_cursor_map_entry_at()`, which gives an entry's key as a cursor and works on every
  map. `bzon_cursor_map_entry()` remains the shortcut for string keys.
- Generated headers name an enum written in `keys` `PREFIX_<FIELD>_KEY_<VALUE>`.
- `bzon inspect`, `bzonc --dump` and `ibzon` show the key type and the keys.
- Fuzzing covers typed keys, through a seventh almanac.

### Changed

- `keys` on a map is no longer rejected as reserved.
- `BZON_ALMANAC_LAYOUT_VERSION` is 4: regenerate `.bzal` files and generated headers.

## 1.0.0-rc3 (2026-12-27)

Third release candidate: maps join 1.0, and `ibzon` joins the tools.

### Format

- New almanac type `map`: string keys chosen by the data, each with a value of one
  `values` schema (SPEC §6.6). Entries are stored sorted by key, with the keys apart from
  the values, so a lookup is a binary search that reads no value.
- The format version stays `0x01`. Files whose almanacs have no map are byte for byte
  what rc1 and rc2 wrote, and so are their schema fingerprints.
- `keys` is reserved on maps, for typed keys later.

### Added

- `ibzon`, a full-screen terminal browser for BZON files: a list of the files written with
  an almanac, the header and structure of a file with the offset, size and compression of
  every value, and extraction of strings and blobs to files. POSIX systems only for now.
- `BZON_MAP`, and `bzon_schema.values`.
- `bzon_cursor_map_get()` and `bzon_cursor_map_entry()`. `bzon_cursor_key()`,
  `bzon_cursor_count()` and `bzon_cursor_path()` work on maps.
- Maps are JSON objects, and `BZON_KIND_OBJECT` in a value tree. Decoding gives their
  entries in key order.
- `bzon inspect` and `ibzon` list map entries; `bzonc` and generated headers accept maps.
- Fuzzing covers maps, through a sixth almanac.

### Changed

- `BZON_ALMANAC_LAYOUT_VERSION` is 3: regenerate `.bzal` files and generated headers.
- JSON pointers in error paths escape `~` and `/` in map keys (RFC 6901).

## 1.0.0-rc2 (2026-12-19)

### Fixed

- `bzonc` builds with GCC 15, which rejected a possibly-`NULL` name passed to a `%s`
  directive in the `--dump` output.

## 1.0.0-rc1 (2026-12-15)

First release candidate. The public API is frozen unless testing finds a problem.

### Format

- Format version `0x01`, the first stable version. Draft (`0x00`) files are rejected.
- Container headers carry a 32-bit schema fingerprint (SPEC §4.8), so a file written with
  a different revision of its almanac is rejected instead of misread.

### Added

- `bzon_version()` and `BZON_VERSION_PRERELEASE`.
- `bzon_almanac_fingerprint()`, and a `PREFIX_FINGERPRINT` constant in generated headers.
- `bzon_encode_opts.max_uncompressed_size`, and `--max-size` in the `bzon` tool.
- Shared libraries: a versioned soname, DLL exports on Windows, and only the public
  functions exported.
- MIT license, and continuous integration on Linux, macOS and Windows.

### Changed

- The encoder fails rather than write a container that inflates past the decoder's
  default limit (1 GiB).
- `BZON_ALMANAC_LAYOUT_VERSION` is 2: regenerate `.bzal` files and generated headers.
- The CMake package accepts any 1.x version at least as new as the one asked for.
- The tools no longer translate line endings on stdin and stdout on Windows.

### Fixed

- `bzon_add_almanac` creates its output directory, which Makefile builds need.
- The library no longer passes a `NULL` pointer to the allocator's `realloc`.
- Messages for malformed containers could lack their reason, depending on the compiler
  (GCC on x86-64, for example).
- Empty JSON strings no longer do arithmetic on a `NULL` pointer.
- Internal functions all have a `bz` prefix, so a static libbzon can't clash with names
  such as `json_parse` in the program that links it.
