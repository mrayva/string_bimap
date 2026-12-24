#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "detail/string_map.hpp"
#include "packed_string_arena.hpp"
#include "serialization.hpp"
#include "types.hpp"

#if defined(STRING_BIMAP_HAS_XCDAT)
#include <xcdat.hpp>
#endif
#if defined(STRING_BIMAP_HAS_MARISA)
#include <marisa.h>
#endif

namespace string_bimap {

class BaseSegment {
public:
    struct BuildItem {
        StringId id;
        std::string value;
    };

    explicit BaseSegment(BackendProfile profile = BackendProfile::FastLookup)
        : profile_(profile) {}

    BaseSegment(const BaseSegment&) = delete;
    BaseSegment& operator=(const BaseSegment&) = delete;
    BaseSegment(BaseSegment&&) noexcept = default;
    BaseSegment& operator=(BaseSegment&&) noexcept = default;
    ~BaseSegment() = default;

    void set_backend_profile(BackendProfile profile) {
        profile_ = profile;
    }

    [[nodiscard]] std::optional<StringId> find_id(std::string_view value) const {
#if defined(STRING_BIMAP_HAS_XCDAT)
        if (use_xcdat_index()) {
            const auto local = trie_->lookup(value);
            if (!local.has_value()) {
                return std::nullopt;
            }
            return local_to_global_[static_cast<std::size_t>(*local)];
        }
#endif
#if defined(STRING_BIMAP_HAS_MARISA)
        if (use_marisa_index()) {
            marisa::Agent agent;
            agent.set_query(value);
            if (!marisa_trie_.lookup(agent)) {
                return std::nullopt;
            }
            return local_to_global_[agent.key().id()];
        }
#endif
        const auto it = detail::map_find(fallback_index_, value);
        if (it == fallback_index_.end()) {
            return std::nullopt;
        }
        return detail::map_value(it);
    }

    [[nodiscard]] bool contains_id(StringId id) const noexcept {
        return id < entries_by_id_.size() && entries_by_id_[id].live();
    }

    [[nodiscard]] std::uint64_t end_id() const noexcept {
        return entries_by_id_.size();
    }

    [[nodiscard]] std::string_view get_string(StringId id) const noexcept {
        if (!contains_id(id)) {
            return {};
        }
        return arena_.view(entries_by_id_[id]);
    }

    [[nodiscard]] std::size_t size() const noexcept {
        return live_size_;
    }

    [[nodiscard]] SegmentMemoryUsage memory_usage() const noexcept {
        SegmentMemoryUsage usage;
        usage.live_string_bytes = live_string_bytes();
        usage.arena_bytes = arena_.bytes_reserved();
        usage.arena_slack_bytes = arena_.bytes_reserved() >= arena_.bytes_used()
                                      ? (arena_.bytes_reserved() - arena_.bytes_used())
                                      : 0;
        usage.entry_table_bytes = entries_by_id_.capacity() * sizeof(EntryLocation);
        usage.id_hole_bytes = entries_by_id_.size() >= live_size_
                                  ? (entries_by_id_.size() - live_size_) * sizeof(EntryLocation)
                                  : 0;
        const auto fallback_usage = detail::estimate_map_memory(fallback_index_);
        usage.fallback_index_bytes = fallback_usage.total_bytes;
        usage.fallback_index_bucket_bytes = fallback_usage.bucket_bytes;
        usage.fallback_index_key_bytes = fallback_usage.key_bytes;
        usage.fallback_index_node_bytes = fallback_usage.node_bytes;
#if defined(STRING_BIMAP_HAS_XCDAT)
        if (use_xcdat_index()) {
            usage.compact_index_bytes += local_to_global_.capacity() * sizeof(StringId);
            usage.compact_index_bytes += static_cast<std::size_t>(xcdat::memory_in_bytes(*trie_));
        }
#endif
#if defined(STRING_BIMAP_HAS_MARISA)
        if (use_marisa_index()) {
            usage.compact_index_bytes += local_to_global_.capacity() * sizeof(StringId);
            usage.compact_index_bytes += marisa_trie_.total_size();
        }
#endif
        return usage;
    }

    [[nodiscard]] bool has_native_compact_index() const noexcept {
#if defined(STRING_BIMAP_HAS_XCDAT)
        if (profile_ == BackendProfile::CompactMemory && trie_.has_value()) {
            return true;
        }
#endif
#if defined(STRING_BIMAP_HAS_MARISA)
        if (profile_ == BackendProfile::CompactMemoryMarisa ||
            profile_ == BackendProfile::CompactMemoryMarisaArrayMap) {
            return marisa_ready_;
        }
#endif
        return false;
    }

    void save_native_storage(const std::string& path) const {
        std::ofstream out(detail::native_base_storage_sidecar_path(path), std::ios::binary);
        if (!out) {
            throw std::runtime_error("failed to open native base sidecar for writing");
        }

        detail::write_bytes(out, detail::kNativeStateMagic.data(), detail::kNativeStateMagic.size());
        detail::write_pod(out, detail::kNativeStateVersion);
        detail::write_pod(out, static_cast<std::uint64_t>(live_size_));
        detail::write_pod(out, static_cast<std::uint64_t>(entries_by_id_.size()));
        if (!entries_by_id_.empty()) {
            out.write(reinterpret_cast<const char*>(entries_by_id_.data()),
                      static_cast<std::streamsize>(entries_by_id_.size() * sizeof(EntryLocation)));
            if (!out) {
                throw std::runtime_error("failed to write native base entry table");
            }
        }

        const auto& bytes = arena_.bytes();
        detail::write_pod(out, static_cast<std::uint64_t>(bytes.size()));
        if (!bytes.empty()) {
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            if (!out) {
                throw std::runtime_error("failed to write native base arena payload");
            }
        }
    }

    [[nodiscard]] bool load_native_storage(const std::string& path) {
        try {
            std::ifstream in(detail::native_base_storage_sidecar_path(path), std::ios::binary);
            if (!in) {
                return false;
            }

            std::array<char, detail::kNativeStateMagic.size()> magic{};
            in.read(magic.data(), static_cast<std::streamsize>(magic.size()));
            if (!in || magic != detail::kNativeStateMagic) {
                throw std::runtime_error("invalid native base sidecar header");
            }

            const auto version = detail::read_pod<std::uint32_t>(in);
            if (version != detail::kNativeStateVersion) {
                throw std::runtime_error("unsupported native base sidecar version");
            }

            const auto expected_live_size = detail::read_pod<std::uint64_t>(in);
            const auto entry_count = detail::read_pod<std::uint64_t>(in);
            if (entry_count > static_cast<std::uint64_t>(kInvalidId)) {
                throw std::runtime_error("native base entry count exceeds StringId limits");
            }
            std::vector<EntryLocation> entries(static_cast<std::size_t>(entry_count));
            if (!entries.empty()) {
                in.read(reinterpret_cast<char*>(entries.data()),
                        static_cast<std::streamsize>(entries.size() * sizeof(EntryLocation)));
                if (!in) {
                    throw std::runtime_error("failed to read native base entry table");
                }
            }

            const auto arena_size = detail::read_pod<std::uint64_t>(in);
            if (arena_size > std::numeric_limits<std::uint32_t>::max()) {
                throw std::runtime_error("native base arena exceeds 32-bit limits");
            }
            std::vector<char> bytes(static_cast<std::size_t>(arena_size));
            if (!bytes.empty()) {
                in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
                if (!in) {
                    throw std::runtime_error("failed to read native base arena payload");
                }
            }

            for (const auto& entry : entries) {
                if (!PackedStringArena::valid_location(entry, bytes)) {
                    throw std::runtime_error("native base entry points outside its arena");
                }
            }
            entries_by_id_ = std::move(entries);
            live_size_ = static_cast<std::size_t>(expected_live_size);
            arena_.restore_bytes(std::move(bytes));
            release_fallback_index();
#if defined(STRING_BIMAP_HAS_XCDAT)
            trie_.reset();
#endif
#if defined(STRING_BIMAP_HAS_MARISA)
            marisa_trie_.clear();
            marisa_ready_ = false;
#endif
            local_to_global_.clear();
            return true;
        } catch (...) {
            clear_storage();
            return false;
        }
    }

    void save_native_compact_index(const std::string& path) const {
#if !defined(STRING_BIMAP_HAS_XCDAT) && !defined(STRING_BIMAP_HAS_MARISA)
        (void)path;
#endif
#if defined(STRING_BIMAP_HAS_XCDAT)
        if (use_xcdat_index()) {
            const auto index_path = detail::compact_trie_sidecar_path(path);
            detail::write_sized_file_transactionally(
                index_path, xcdat::memory_in_bytes(*trie_),
                [&](const std::string& temp_path) { xcdat::save(*trie_, temp_path); });
            detail::write_compact_ids({index_path, detail::compact_ids_sidecar_path(path)},
                                      local_to_global_);
            return;
        }
#endif
#if defined(STRING_BIMAP_HAS_MARISA)
        if (use_marisa_index()) {
            const auto index_path = detail::compact_marisa_sidecar_path(path);
            detail::write_sized_file_transactionally(
                index_path, marisa_trie_.io_size(),
                [&](const std::string& temp_path) { marisa_trie_.save(temp_path.c_str()); });
            detail::write_compact_ids({index_path, detail::compact_ids_sidecar_path(path)},
                                      local_to_global_);
            return;
        }
#endif
        throw std::runtime_error("compact index is not available");
    }

    // Sorts items by ID while storing them; they stay usable for rebuild().
    [[nodiscard]] bool load_native_compact_index(std::vector<BuildItem>& items,
                                                 const std::string& path) {
        rebuild_storage(items);
        return load_native_compact_index_from_storage(path);
    }

    [[nodiscard]] bool load_native_compact_index_from_storage(const std::string& path) {
#if !defined(STRING_BIMAP_HAS_XCDAT) && !defined(STRING_BIMAP_HAS_MARISA)
        (void)path;
#endif
#if defined(STRING_BIMAP_HAS_XCDAT)
        if (profile_ == BackendProfile::CompactMemory) {
            try {
                release_fallback_index();
                const auto index_path = detail::compact_trie_sidecar_path(path);
                local_to_global_ = detail::read_compact_ids<StringId>(
                    {index_path, detail::compact_ids_sidecar_path(path)});
                trie_ = xcdat::load<TrieType>(index_path);
                if (!trie_.has_value() || local_to_global_.size() != trie_->num_keys()) {
                    throw std::runtime_error("compact trie sidecar size mismatch");
                }
                if (!validate_lookup_against_storage()) {
                    throw std::runtime_error("compact trie sidecar does not match base storage");
                }
                return true;
            } catch (...) {
                trie_.reset();
                local_to_global_.clear();
                return false;
            }
        }
#endif
#if defined(STRING_BIMAP_HAS_MARISA)
        if (profile_ == BackendProfile::CompactMemoryMarisa ||
            profile_ == BackendProfile::CompactMemoryMarisaArrayMap) {
            try {
                release_fallback_index();
                const auto index_path = detail::compact_marisa_sidecar_path(path);
                local_to_global_ = detail::read_compact_ids<StringId>(
                    {index_path, detail::compact_ids_sidecar_path(path)});
                marisa_trie_.load(index_path.c_str());
                if (local_to_global_.size() != marisa_trie_.num_keys()) {
                    throw std::runtime_error("compact marisa sidecar size mismatch");
                }
                marisa_ready_ = true;
                if (!validate_lookup_against_storage()) {
                    throw std::runtime_error("compact marisa sidecar does not match base storage");
                }
                return true;
            } catch (...) {
                marisa_trie_.clear();
                local_to_global_.clear();
                marisa_ready_ = false;
                return false;
            }
        }
#endif
        return false;
    }

    // Rebuilds the profile's index when its sidecars are missing or rejected.
    void rebuild_lookup_from_storage() {
        if (!builds_compact_index()) {
            // Index straight from the arena; this runs on every native load.
            release_fallback_index();
            detail::map_reserve(fallback_index_, live_size_);
            for (StringId id = 0; id < entries_by_id_.size(); ++id) {
                if (entries_by_id_[id].live()) {
                    detail::map_insert_or_assign(fallback_index_, get_string(id), id);
                }
            }
            return;
        }
        std::vector<BuildItem> items;
        items.reserve(live_size_);
        for (StringId id = 0; id < entries_by_id_.size(); ++id) {
            if (entries_by_id_[id].live()) {
                items.push_back(BuildItem{id, std::string(get_string(id))});
            }
        }
        build_lookup(items);
    }

    template <class Func>
    void for_each_with_prefix(std::string_view prefix, Func&& func) const {
#if defined(STRING_BIMAP_HAS_XCDAT)
        if (use_xcdat_index()) {
            std::vector<StringId> ids;
            trie_->predictive_search(prefix, [&](std::uint64_t local_id, std::string_view) {
                const auto id = local_to_global_[static_cast<std::size_t>(local_id)];
                if (id != kInvalidId) {
                    ids.push_back(id);
                }
            });
            std::sort(ids.begin(), ids.end());
            for (const auto id : ids) {
                func(id, get_string(id));
            }
            return;
        }
#endif
#if defined(STRING_BIMAP_HAS_MARISA)
        if (use_marisa_index()) {
            std::vector<StringId> ids;
            marisa::Agent agent;
            agent.set_query(prefix);
            while (marisa_trie_.predictive_search(agent)) {
                const auto id = local_to_global_[agent.key().id()];
                if (id != kInvalidId) {
                    ids.push_back(id);
                }
            }
            std::sort(ids.begin(), ids.end());
            for (const auto id : ids) {
                func(id, get_string(id));
            }
            return;
        }
#endif
        for (StringId id = 0; id < entries_by_id_.size(); ++id) {
            if (!entries_by_id_[id].live()) {
                continue;
            }
            const auto value = arena_.view(entries_by_id_[id]);
            if (value.substr(0, prefix.size()) == prefix) {
                func(id, value);
            }
        }
    }

    template <class Func>
    void for_each_with_prefix_unordered(std::string_view prefix, Func&& func) const {
#if defined(STRING_BIMAP_HAS_XCDAT)
        if (use_xcdat_index()) {
            trie_->predictive_search(prefix, [&](std::uint64_t local_id, std::string_view) {
                const auto id = local_to_global_[static_cast<std::size_t>(local_id)];
                if (id != kInvalidId) {
                    func(id, get_string(id));
                }
            });
            return;
        }
#endif
#if defined(STRING_BIMAP_HAS_MARISA)
        if (use_marisa_index()) {
            marisa::Agent agent;
            agent.set_query(prefix);
            while (marisa_trie_.predictive_search(agent)) {
                const auto id = local_to_global_[agent.key().id()];
                if (id != kInvalidId) {
                    func(id, get_string(id));
                }
            }
            return;
        }
#endif
        for_each_with_prefix(prefix, std::forward<Func>(func));
    }

    void rebuild(std::vector<BuildItem> items) {
        rebuild_storage(items);
        build_lookup(items);
    }

private:
    // The index must hold exactly the stored strings. Checking only that every
    // stored string resolves would accept a stale index with extra keys, which
    // would make erased strings findable again.
    [[nodiscard]] bool validate_lookup_against_storage() const {
        std::size_t stored = 0;
        for (StringId id = 0; id < entries_by_id_.size(); ++id) {
            if (!entries_by_id_[id].live()) {
                continue;
            }
            if (find_id(get_string(id)) != id) {
                return false;
            }
            ++stored;
        }
        return stored == local_to_global_.size();
    }

    [[nodiscard]] std::size_t live_string_bytes() const noexcept {
        std::size_t total = 0;
        for (const auto& entry : entries_by_id_) {
            if (entry.live()) {
                total += entry.length;
            }
        }
        return total;
    }

    void release_fallback_index() {
        detail::StringIdMap empty;
        fallback_index_.swap(empty);
    }

    void clear_storage() {
        arena_.clear();
        entries_by_id_.clear();
        live_size_ = 0;
#if defined(STRING_BIMAP_HAS_XCDAT)
        trie_.reset();
#endif
#if defined(STRING_BIMAP_HAS_MARISA)
        marisa_trie_.clear();
        marisa_ready_ = false;
#endif
        local_to_global_.clear();
        release_fallback_index();
    }

    void rebuild_storage(std::vector<BuildItem>& items) {
        std::sort(items.begin(), items.end(), [](const BuildItem& lhs, const BuildItem& rhs) {
            if (lhs.id != rhs.id) {
                return lhs.id < rhs.id;
            }
            return lhs.value < rhs.value;
        });

        std::size_t reserve_bytes = 0;
        StringId max_id = 0;
        for (const auto& item : items) {
            reserve_bytes += item.value.size() + 1;
            max_id = std::max(max_id, item.id);
        }

        arena_.clear(reserve_bytes);
        entries_by_id_.assign(items.empty() ? 0 : static_cast<std::size_t>(max_id) + 1, EntryLocation{});
        live_size_ = 0;

        for (const auto& item : items) {
            entries_by_id_[item.id] = arena_.append(item.value);
            ++live_size_;
        }
    }

    // Whether build_lookup() makes a trie for this profile rather than a hash map.
    [[nodiscard]] bool builds_compact_index() const noexcept {
#if defined(STRING_BIMAP_HAS_XCDAT)
        if (profile_ == BackendProfile::CompactMemory) {
            return true;
        }
#endif
#if defined(STRING_BIMAP_HAS_MARISA)
        if (profile_ == BackendProfile::CompactMemoryMarisa ||
            profile_ == BackendProfile::CompactMemoryMarisaArrayMap) {
            return true;
        }
#endif
        return false;
    }

    [[nodiscard]] bool use_xcdat_index() const noexcept {
#if defined(STRING_BIMAP_HAS_XCDAT)
        return profile_ == BackendProfile::CompactMemory && trie_.has_value();
#else
        return false;
#endif
    }

    [[nodiscard]] bool use_marisa_index() const noexcept {
#if defined(STRING_BIMAP_HAS_MARISA)
        return (profile_ == BackendProfile::CompactMemoryMarisa ||
                profile_ == BackendProfile::CompactMemoryMarisaArrayMap) &&
               marisa_ready_;
#else
        return false;
#endif
    }

    // Builds the lookup index over items, whose values are unique and non-empty.
    void build_lookup(const std::vector<BuildItem>& items) {
        release_fallback_index();
        local_to_global_.clear();
#if defined(STRING_BIMAP_HAS_XCDAT)
        trie_.reset();
#endif
#if defined(STRING_BIMAP_HAS_MARISA)
        marisa_trie_.clear();
        marisa_ready_ = false;
#endif
        if (items.empty()) {
            return;
        }

#if defined(STRING_BIMAP_HAS_XCDAT)
        if (profile_ == BackendProfile::CompactMemory) {
            // xcdat requires sorted keys.
            std::vector<std::string_view> keys;
            keys.reserve(items.size());
            for (const auto& item : items) {
                keys.push_back(item.value);
            }
            std::sort(keys.begin(), keys.end());
            trie_ = TrieType(keys);
            local_to_global_.assign(keys.size(), kInvalidId);
            for (const auto& item : items) {
                const auto local = trie_->lookup(item.value);
                if (local.has_value()) {
                    local_to_global_[static_cast<std::size_t>(*local)] = item.id;
                }
            }
            return;
        }
#endif

#if defined(STRING_BIMAP_HAS_MARISA)
        if (profile_ == BackendProfile::CompactMemoryMarisa ||
            profile_ == BackendProfile::CompactMemoryMarisaArrayMap) {
            marisa::Keyset keyset;
            for (const auto& item : items) {
                keyset.push_back(std::string_view(item.value));
            }
            marisa_trie_.build(keyset);
            marisa_ready_ = true;
            // build() records each key's trie ID back into the keyset.
            local_to_global_.assign(marisa_trie_.num_keys(), kInvalidId);
            for (std::size_t i = 0; i < items.size(); ++i) {
                local_to_global_[keyset[i].id()] = items[i].id;
            }
            return;
        }
#endif

        detail::map_reserve(fallback_index_, items.size());
        for (const auto& item : items) {
            detail::map_insert_or_assign(fallback_index_, item.value, item.id);
        }
    }

    PackedStringArena arena_;
    std::vector<EntryLocation> entries_by_id_;
    detail::StringIdMap fallback_index_;
    BackendProfile profile_;
    std::size_t live_size_ = 0;

#if defined(STRING_BIMAP_HAS_XCDAT)
    using TrieType = xcdat::trie_8_type;
    std::optional<TrieType> trie_;
#endif
#if defined(STRING_BIMAP_HAS_MARISA)
    marisa::Trie marisa_trie_;
    bool marisa_ready_ = false;
#endif
    std::vector<StringId> local_to_global_;
};

}  // namespace string_bimap
