#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <istream>
#include <iterator>
#include <limits>
#include <optional>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace string_bimap::detail {

inline constexpr std::array<char, 8> kFileMagic = {'S', 'T', 'R', 'B', 'M', 'A', 'P', '1'};
inline constexpr std::uint32_t kFormatVersion = 4;
inline constexpr std::array<char, 8> kNativeStateMagic = {'S', 'B', 'N', 'A', 'T', 'I', 'V', 'E'};
inline constexpr std::uint32_t kNativeStateVersion = 4;

template <class T, bool = std::is_enum<T>::value>
struct SerializedValueType {
    using type = T;
};

template <class T>
struct SerializedValueType<T, true> {
    using type = typename std::underlying_type<T>::type;
};

template <class T>
using SerializedValue = typename SerializedValueType<T>::type;

template <class T>
using SerializedUnsigned = typename std::make_unsigned<SerializedValue<T>>::type;

template <class T>
constexpr SerializedUnsigned<T> serialized_unsigned(T value) noexcept {
    static_assert(std::is_integral<SerializedValue<T>>::value,
                  "serialized values must be integral or enum types");
    return static_cast<SerializedUnsigned<T>>(static_cast<SerializedValue<T>>(value));
}

template <class T, class Func>
void for_each_serialized_byte(T value, Func&& func) {
    static_assert(sizeof(SerializedValue<T>) <= sizeof(std::uint64_t),
                  "serialized values wider than 64 bits are unsupported");
    auto encoded = static_cast<std::uint64_t>(serialized_unsigned(value));
    for (std::size_t i = 0; i < sizeof(SerializedValue<T>); ++i) {
        func(static_cast<unsigned char>(encoded & std::uint64_t{0xFF}));
        encoded >>= 8U;
    }
}

template <class T>
void write_pod(std::ostream& out, const T& value) {
    std::array<unsigned char, sizeof(SerializedValue<T>)> bytes{};
    std::size_t offset = 0;
    for_each_serialized_byte(value, [&](unsigned char byte) { bytes[offset++] = byte; });
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    if (!out) {
        throw std::runtime_error("failed to write serialized dictionary data");
    }
}

template <class T>
T read_pod(std::istream& in) {
    std::array<unsigned char, sizeof(SerializedValue<T>)> bytes{};
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!in) {
        throw std::runtime_error("failed to read serialized dictionary data");
    }
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        value |= static_cast<std::uint64_t>(bytes[i]) << (i * 8U);
    }
    return static_cast<T>(static_cast<SerializedValue<T>>(
        static_cast<SerializedUnsigned<T>>(value)));
}

inline void write_bytes(std::ostream& out, const char* data, std::size_t size) {
    if (size > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max())) {
        throw std::length_error("serialized dictionary payload exceeds stream limits");
    }
    out.write(data, static_cast<std::streamsize>(size));
    if (!out) {
        throw std::runtime_error("failed to write serialized dictionary payload");
    }
}

inline constexpr std::uint64_t kFnv1aSeed = 14695981039346656037ULL;

inline std::uint64_t fnv1a(std::string_view bytes,
                           std::uint64_t hash = kFnv1aSeed) noexcept {
    for (const char byte : bytes) {
        hash ^= static_cast<unsigned char>(byte);
        hash *= 1099511628211ULL;
    }
    return hash;
}

inline std::string read_string(std::istream& in, std::size_t size) {
    std::string value(size, '\0');
    if (size != 0) {
        in.read(&value[0], static_cast<std::streamsize>(size));
        if (!in) {
            throw std::runtime_error("failed to read serialized string payload");
        }
    }
    return value;
}

inline std::string read_string_incremental(std::istream& in, std::size_t size) {
    constexpr std::size_t kChunkSize = std::size_t{64} * 1024;
    std::array<char, kChunkSize> buffer{};
    std::string value;
    value.reserve(size < kChunkSize ? size : kChunkSize);
    while (value.size() < size) {
        const auto remaining = size - value.size();
        const auto chunk_size = remaining < buffer.size() ? remaining : buffer.size();
        in.read(buffer.data(), static_cast<std::streamsize>(chunk_size));
        if (!in) {
            throw std::runtime_error("failed to read serialized string payload");
        }
        value.append(buffer.data(), chunk_size);
    }
    return value;
}

inline std::optional<std::uint64_t> remaining_bytes(std::istream& in) {
    const auto original_state = in.rdstate();
    const auto current = in.tellg();
    if (current == std::istream::pos_type(-1)) {
        in.clear(original_state);
        return std::nullopt;
    }

    in.seekg(0, std::ios::end);
    const auto end = in.tellg();
    in.clear();
    in.seekg(current);
    if (!in || end == std::istream::pos_type(-1) || end < current) {
        in.clear(original_state);
        return std::nullopt;
    }
    in.clear(original_state);
    return static_cast<std::uint64_t>(end - current);
}

inline std::string transactional_temp_path(const std::string& path) {
    return path + ".string_bimap.tmp";
}

template <class Writer>
void write_file_transactionally(const std::string& path, Writer&& writer) {
    const auto temp_path = transactional_temp_path(path);
    std::error_code ec;
    std::filesystem::remove(temp_path, ec);

    try {
        std::ofstream out(temp_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw std::runtime_error("failed to open temporary snapshot file: " + temp_path);
        }
        writer(out);
        out.close();
        if (!out) {
            throw std::runtime_error("failed to close temporary snapshot file: " + temp_path);
        }

        ec.clear();
        std::filesystem::rename(temp_path, path, ec);
        if (ec) {
            throw std::runtime_error("failed to replace snapshot file: " + ec.message());
        }
    } catch (...) {
        ec.clear();
        std::filesystem::remove(temp_path, ec);
        throw;
    }
}

inline std::string compact_trie_sidecar_path(const std::string& path) {
    return path + ".compact.xcdat";
}

inline std::string compact_marisa_sidecar_path(const std::string& path) {
    return path + ".compact.marisa";
}

inline std::string compact_ids_sidecar_path(const std::string& path) {
    return path + ".compact.ids";
}

inline std::string native_state_sidecar_path(const std::string& path) {
    return path + ".native.state";
}

inline std::string native_base_storage_sidecar_path(const std::string& path) {
    return path + ".native.base";
}

inline std::string native_delta_storage_sidecar_path(const std::string& path) {
    return path + ".native.delta";
}

inline std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("failed to open sidecar for reading: " + path);
    }
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// Publishes a file produced by a library that writes to a path and may not report
// short writes, so the result is checked against the size it should have.
template <class Writer>
void write_sized_file_transactionally(const std::string& path, std::uint64_t expected_size,
                                      Writer&& writer) {
    const auto temp_path = transactional_temp_path(path);
    std::error_code ec;
    try {
        writer(temp_path);
        if (std::filesystem::file_size(temp_path) != expected_size) {
            throw std::runtime_error("incomplete sidecar write: " + path);
        }
        std::filesystem::rename(temp_path, path);
    } catch (...) {
        std::filesystem::remove(temp_path, ec);
        throw;
    }
}

// Named so the two paths cannot be passed in the wrong order.
struct CompactSidecarPaths {
    std::string index;
    std::string ids;
};

// The compact ID sidecar is a count, the IDs, and a checksum over both and the
// index file they belong to. The trie libraries trust what they read, so the
// index must not be loaded until the checksum matches. This detects damage and
// mismatched files; it is not tamper protection.
template <class T>
void write_compact_ids(const CompactSidecarPaths& paths, const std::vector<T>& ids) {
    static_assert(std::is_trivially_copyable<T>::value, "T must be trivially copyable");
    std::ostringstream payload_stream(std::ios::binary);
    write_pod(payload_stream, static_cast<std::uint64_t>(ids.size()));
    payload_stream.write(reinterpret_cast<const char*>(ids.data()),
                         static_cast<std::streamsize>(ids.size() * sizeof(T)));
    const std::string payload = payload_stream.str();
    const auto checksum = fnv1a(payload, fnv1a(read_file(paths.index)));
    write_file_transactionally(paths.ids, [&](std::ostream& out) {
        write_bytes(out, payload.data(), payload.size());
        write_pod(out, checksum);
    });
}

// Returns the IDs only if they and the index file match the stored checksum.
template <class T>
std::vector<T> read_compact_ids(const CompactSidecarPaths& paths) {
    static_assert(std::is_trivially_copyable<T>::value, "T must be trivially copyable");
    constexpr std::size_t kFieldSize = sizeof(std::uint64_t);
    const std::string file = read_file(paths.ids);
    if (file.size() < 2 * kFieldSize) {
        throw std::runtime_error("compact ID sidecar is truncated: " + paths.ids);
    }
    const auto payload = std::string_view(file).substr(0, file.size() - kFieldSize);
    std::istringstream trailer(file.substr(payload.size()), std::ios::binary);
    if (read_pod<std::uint64_t>(trailer) != fnv1a(payload, fnv1a(read_file(paths.index)))) {
        throw std::runtime_error("compact sidecar checksum mismatch: " + paths.ids);
    }
    std::istringstream header(file.substr(0, kFieldSize), std::ios::binary);
    const auto count = read_pod<std::uint64_t>(header);
    const auto id_bytes = payload.size() - kFieldSize;
    if (id_bytes % sizeof(T) != 0 || count != id_bytes / sizeof(T)) {
        throw std::runtime_error("compact ID sidecar size mismatch: " + paths.ids);
    }
    std::vector<T> ids(static_cast<std::size_t>(count));
    if (!ids.empty()) {
        std::memcpy(ids.data(), payload.data() + kFieldSize, id_bytes);
    }
    return ids;
}

}  // namespace string_bimap::detail
