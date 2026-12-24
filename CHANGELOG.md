# Changelog

## Unreleased

### Fixed

- The vendored `xcdat` `prefix_search` reporting strings that are not stored
  keys (overlay port 0.2.2#2). `StringBimap` does not call it.

- `PthashBimap`'s CSV loaders silently ignoring a column name when
  `has_header` is false. They now throw `std::invalid_argument`.

## 0.2.1 - 2026-12-23

If you use `CompactMemory`, reinstall the `xcdat` overlay port and rebuild.
Saved files do not need to be rebuilt.

### Fixed

- `CompactMemory` returning another string's ID, or reading out of bounds, for
  lookups containing NUL bytes once a stored string contained one.
- `CompactMemory` prefix search returning strings shorter than the prefix.
  Both fixes are in the vendored `xcdat` headers (overlay port 0.2.2#1); saved
  files are unaffected.
- The benchmarks querying in sorted order, double-counting short strings in the
  baseline memory figures, and including a second operation in the
  `get_string` and `find_id_loaded` timings. Earlier figures for these are not
  comparable.
- The benchmark accepting misspelled phase names.

### Removed

- The benchmark's `--release-serialized-before-load` option, which did nothing.

## 0.2.0 - 2026-12-23

Changes since the initial 0.1.0 commit. 0.1.0 was never tagged, and some fixes
below apply to features that were only available from `main` in between.

### Upgrading from 0.1.0

- Snapshots written by 0.1.0 cannot be loaded: the file magic is now
  `STRBMAP1`. Export the strings and IDs with 0.1.0 and rebuild if you need them.
- The default profile, `FastLookup`, uses standard containers. 0.1.0 used
  `xcdat` and `hat-trie` whenever they were available; choose a compact profile
  to keep using a compact backend.
- With the hat-trie or array-hash delta index, `insert()` rejects keys over
  65534 bytes with `std::length_error`.
- Removed `LookupResult`, the `StringView` alias, and
  `Tombstones::remove()`/`empty()`.

If you built from `main` before this release:

- The `CompactMemoryFst`, `CompactMemoryKeyvi`, and `CompactMemoryMarisaFsst`
  profiles are gone.
- Older native and compact sidecars are ignored; loading falls back to the
  logical snapshot.
- `PthashBimap` files older than format version 3 must be rebuilt.

### Added

- Selectable backend profiles, with `marisa-trie` and `array-hash` backends.
- Optional `string_bimap::PthashBimap` for deterministic runtime-built static
  vocabularies backed by `pthash`, with native sidecar persistence, CSV-column
  and JSON string-array helpers, and a command-line tool.
- Compaction policy APIs, `try_get_string(id)`, and internal memory accounting.
- `LoadOptions::max_id_space` for loading untrusted snapshots.
- Benchmark harness, matrix automation, and focused test suites.

### Changed

- The logical snapshot format is versioned, little-endian, and bounds-checked
  before allocating; `PthashBimap` files follow the same rules.
- Snapshots and sidecars are written transactionally, and compact and PTHash
  sidecars are checksummed before they are read.
- Faster compaction, and a delta entry table that covers only delta IDs.
- The vcpkg baseline is 2026.10.16; the `xcdat` overlay port declares 0.2.2.
- While the version is 0.x, the installed package only satisfies
  `find_package` requests for the same minor version.

### Fixed

- Damaged `xcdat`, `marisa`, or PTHash sidecars crashing or hanging a load.
- Erased strings becoming findable again after loading a stale compact sidecar.
- A rejected long key leaving the dictionary half-updated and producing
  unloadable snapshots.
- A use-after-free when inserting a view into the dictionary's own delta storage.
- `load(path)` failing when it could not write compact sidecars.
- `by_id()` truncating wide IDs.
- CSV multi-line fields and byte order marks.
- The pthash tool's handling of unknown, reordered, or invalid CSV arguments.
- Installed packages advertising disabled backends.
- `-Werror` builds with GCC 15 optimizations.

## 0.1.0

- Initial public repository version of `string_bimap`.
- Stable-ID string dictionary with:
  - mutable delta overlay
  - compact static base backends
  - iteration and prefix queries
  - binary save/load
  - compaction support
