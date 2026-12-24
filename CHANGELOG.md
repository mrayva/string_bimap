# Changelog

## Unreleased

- Fixed damaged `xcdat` and `marisa` sidecars crashing `StringBimap::load()`.
  They are now checksummed and written transactionally; older compact sidecars
  are ignored and rebuilt.
- The pthash tool now rejects a non-numeric `--csv-index`, and `--csv-column`
  combined with `--csv-no-header`.
- Fixed erased strings becoming findable again when a stale compact sidecar was
  loaded.
- Fixed a rejected long key leaving the dictionary half-updated and producing
  unloadable snapshots, and a use-after-free when inserting a view into the
  dictionary's own delta storage.
- `PthashBimap` sidecars are now checksummed before PTHash reads them, and both
  the snapshot and sidecar are written transactionally. Older sidecars are
  ignored and the index is rebuilt.
- The delta entry table now covers only delta IDs. This changes the native
  snapshot sidecar version; older sidecars are ignored.
- `load(path)` no longer fails when it cannot write compact sidecars.
- Added `LoadOptions::max_id_space` for loading untrusted snapshots.
- Made compaction skip unused sorting and copying.
- Fixed `by_id()` truncating wide IDs, CSV multi-line fields and byte order
  marks, the pthash tool's handling of unknown or reordered flags, and installed
  packages advertising disabled backends.
- Updated the vcpkg baseline to 2026.10.16 and `actions/checkout` to v7.0.1.
- Removed experimental transducer/FST-style backends:
  - `CompactMemoryFst`
  - `CompactMemoryKeyvi`
  - `CompactMemoryMarisaFsst`
- Simplified the static base implementation to the supported backends:
  - fallback map
  - `xcdat`
  - `marisa-trie`
- Changed serialized file magic from the old repo-era value to `STRBMAP1`.
- Added explicit benchmark-sidecar reporting and mixed-vs-compacted snapshot comparison.
- Added compaction policy APIs and benchmark visibility for them.
- Added `try_get_string(id)` to disambiguate missing/deleted IDs.
- Split the old monolithic smoke test into focused core, persistence, and query tests.
- Added benchmark matrix automation.
- Added richer internal memory accounting.
- Added optional `string_bimap::PthashBimap` for deterministic runtime-built static vocabularies backed by `pthash`.
- Added native file-sidecar persistence for `PthashBimap` so file-based loads can reuse the built MPHF without rebuilding it.
- Added CSV-column and JSON string-array initialization helpers for `PthashBimap`.
- Made the `PthashBimap` logical file format little-endian and bounds-checked
  claimed string/entry sizes against the remaining payload before allocating,
  matching the `StringBimap` snapshot hardening. Bumped the format version to 3;
  files written by older versions must be rebuilt.
- Removed dead APIs (`Tombstones::remove()`/`empty()`, `LookupResult`, the
  `StringView` alias) and de-duplicated the `CountingSerializer` helper shared
  by the array-hash and hat-trie memory estimators.
- Corrected the vendored `xcdat` overlay port's `vcpkg.json` to declare 0.2.2
  (the version its headers actually match); no header changes were needed.

## 0.1.0

- Initial public repository version of `string_bimap`.
- Stable-ID string dictionary with:
  - mutable delta overlay
  - compact static base backends
  - iteration and prefix queries
  - binary save/load
  - compaction support
