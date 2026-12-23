# Changelog

## Unreleased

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
