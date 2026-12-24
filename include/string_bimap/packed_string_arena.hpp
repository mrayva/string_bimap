#pragma once

#include <cstddef>
#include <cstring>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "types.hpp"

namespace string_bimap {

class PackedStringArena {
public:
    explicit PackedStringArena(std::size_t reserve_bytes = 0) {
        clear(reserve_bytes);
    }

    [[nodiscard]] EntryLocation append(std::string_view value) {
        if (value.size() > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
            throw std::length_error("string exceeds 32-bit arena limits");
        }
        if (bytes_.size() > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max()) - value.size() - 1) {
            throw std::length_error("arena exceeds 32-bit offset limits");
        }

        const auto offset = static_cast<std::uint32_t>(bytes_.size());
        // value may point into this arena (a substring of a stored string), so
        // remember its position before growing the buffer invalidates it.
        const std::less<const char*> before;
        const bool aliases = !value.empty() && !before(value.data(), bytes_.data()) &&
                             before(value.data(), bytes_.data() + bytes_.size());
        const auto alias_offset =
            aliases ? static_cast<std::size_t>(value.data() - bytes_.data()) : std::size_t{0};
        bytes_.resize(bytes_.size() + value.size() + 1, '\0');
        if (!value.empty()) {
            const char* source = aliases ? bytes_.data() + alias_offset : value.data();
            std::memcpy(bytes_.data() + offset, source, value.size());
        }
        return EntryLocation{offset, static_cast<std::uint32_t>(value.size())};
    }

    [[nodiscard]] std::string_view view(const EntryLocation& location) const noexcept {
        if (!location.live()) {
            return {};
        }
        return std::string_view(bytes_.data() + location.offset, location.length);
    }

    [[nodiscard]] const char* c_str(const EntryLocation& location) const noexcept {
        if (!location.live()) {
            return nullptr;
        }
        return bytes_.data() + location.offset;
    }

    [[nodiscard]] std::size_t bytes_used() const noexcept {
        return bytes_.size();
    }

    [[nodiscard]] std::size_t bytes_reserved() const noexcept {
        return bytes_.capacity();
    }

    [[nodiscard]] const std::vector<char>& bytes() const noexcept {
        return bytes_;
    }

    void restore_bytes(std::vector<char> bytes) {
        if (bytes.empty() || bytes.front() != '\0') {
            throw std::runtime_error("packed string arena payload is missing the sentinel byte");
        }
        bytes_ = std::move(bytes);
    }

    [[nodiscard]] static bool valid_location(const EntryLocation& location,
                                             const std::vector<char>& bytes) noexcept {
        if (!location.live()) {
            return location.length == 0;
        }
        const auto offset = static_cast<std::size_t>(location.offset);
        const auto length = static_cast<std::size_t>(location.length);
        return offset < bytes.size() && length < bytes.size() - offset &&
               bytes[offset + length] == '\0';
    }

    void clear(std::size_t reserve_bytes = 0) {
        // Sized up and back down rather than reserve() plus an append, which GCC 15
        // rejects with false -Werror diagnostics when optimizing.
        bytes_.clear();
        bytes_.resize(reserve_bytes + 1);
        bytes_.resize(1);
    }

private:
    std::vector<char> bytes_;
};

}  // namespace string_bimap
