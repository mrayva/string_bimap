#pragma once

#include <cstdint>
#include <limits>

namespace string_bimap {

using StringId = std::uint32_t;

inline constexpr StringId kInvalidId = std::numeric_limits<StringId>::max();

enum class BackendProfile : std::uint8_t {
    FastLookup = 0,
    CompactMemory = 1,
    CompactMemoryMarisa = 2,
    FastLookupArrayMap = 6,
    CompactMemoryMarisaArrayMap = 7,
};

struct LoadOptions {
    // Largest ID space (highest ever assigned ID + 1) a snapshot may declare.
    // Memory use grows with this value, not with the number of live strings, so
    // set a limit when loading untrusted files.
    StringId max_id_space = kInvalidId;
};

struct EntryLocation {
    std::uint32_t offset = 0;
    std::uint32_t length = 0;

    [[nodiscard]] bool live() const noexcept {
        return offset != 0;
    }
};

struct SegmentMemoryUsage {
    std::size_t live_string_bytes = 0;
    std::size_t arena_bytes = 0;
    std::size_t arena_slack_bytes = 0;
    std::size_t entry_table_bytes = 0;
    std::size_t id_hole_bytes = 0;
    std::size_t fallback_index_bytes = 0;
    std::size_t fallback_index_bucket_bytes = 0;
    std::size_t fallback_index_key_bytes = 0;
    std::size_t fallback_index_node_bytes = 0;
    std::size_t compact_index_bytes = 0;
    std::size_t auxiliary_bytes = 0;

    [[nodiscard]] std::size_t total_bytes() const noexcept {
        return arena_bytes + entry_table_bytes + fallback_index_bytes + compact_index_bytes + auxiliary_bytes;
    }
};

struct StringBimapMemoryUsage {
    SegmentMemoryUsage base;
    SegmentMemoryUsage delta;
    std::size_t tombstone_bytes = 0;
    std::size_t bookkeeping_bytes = 0;

    [[nodiscard]] std::size_t total_bytes() const noexcept {
        return base.total_bytes() + delta.total_bytes() + tombstone_bytes + bookkeeping_bytes;
    }
};

struct CompactionStats {
    std::size_t total_ids = 0;
    std::size_t live_ids = 0;
    std::size_t base_live_ids = 0;
    std::size_t delta_live_ids = 0;
    std::size_t tombstone_ids = 0;
    std::size_t delta_bytes = 0;

    [[nodiscard]] double delta_fraction() const noexcept {
        return live_ids == 0 ? 0.0 : static_cast<double>(delta_live_ids) / static_cast<double>(live_ids);
    }

    [[nodiscard]] double tombstone_fraction() const noexcept {
        return total_ids == 0 ? 0.0 : static_cast<double>(tombstone_ids) / static_cast<double>(total_ids);
    }
};

struct CompactionPolicy {
    std::size_t min_delta_ids = 1024;
    double max_delta_fraction = 0.15;
    std::size_t min_tombstone_ids = 1024;
    double max_tombstone_fraction = 0.10;
    std::size_t min_delta_bytes = std::size_t{1} << 20U;
};

}  // namespace string_bimap
