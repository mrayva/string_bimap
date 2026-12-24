#pragma once

#include <algorithm>
#include <cstdint>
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
#include <utility>
#include <variant>
#include <vector>

#include "serialization.hpp"
#include "types.hpp"

#if defined(STRING_BIMAP_HAS_PTHASH)
#if !defined(STRING_BIMAP_PTHASH_V2)
#include <xxh3.h>
#endif

#include <essentials.hpp>
#include <pthash.hpp>
#endif

namespace string_bimap {

enum class PthashIdWidth : std::uint8_t {
    U8 = 1,
    U16 = 2,
    U32 = 4,
};

using PthashCompactId = std::variant<std::uint8_t, std::uint16_t, std::uint32_t>;

struct PthashBuildOptions {
    std::uint64_t initial_seed = 0;
    std::uint64_t max_seed_attempts = 1024;
    double lambda = 4.5;
};

struct PthashBimapMemoryUsage {
    std::size_t string_bytes = 0;
    std::size_t string_vector_bytes = 0;
    std::size_t mph_bytes = 0;
    std::size_t bookkeeping_bytes = 0;

    [[nodiscard]] std::size_t total_bytes() const noexcept {
        return string_bytes + string_vector_bytes + mph_bytes + bookkeeping_bytes;
    }
};

struct PthashIdInfo {
    PthashIdWidth width = PthashIdWidth::U8;
    std::size_t width_bytes = 1;
    std::uint32_t max_dense_id = 0;
    std::size_t cardinality = 0;
};

namespace detail {

inline constexpr std::string_view kPthashFileMagic = "STRBMPH1";
inline constexpr std::uint32_t kPthashFormatVersion = 3;
#if defined(STRING_BIMAP_PTHASH_V2)
inline constexpr std::uint8_t kPthashHashAlgorithm = 2;
#else
inline constexpr std::uint8_t kPthashHashAlgorithm = 1;
#endif

inline std::string native_pthash_sidecar_path(const std::string& path) {
    return path + ".native.pthash";
}

// Length-prefixed strings use the same little-endian, bounds-checked
// primitives as the StringBimap logical snapshot format (serialization.hpp),
// so both formats survive cross-platform transfer and reject malformed
// claimed sizes before allocating.
inline void write_string(std::ostream& out, std::string_view value) {
    if (value.size() > std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error("pthash bimap string exceeds the file format limit");
    }
    write_pod(out, static_cast<std::uint32_t>(value.size()));
    write_bytes(out, value.data(), value.size());
}

// Reads a length-prefixed string, bounding the claimed length against the
// remaining stream size (when known) before allocating. This prevents a
// corrupt or truncated file from forcing a multi-gigabyte allocation attempt.
inline std::string read_bounded_string(std::istream& in, std::optional<std::uint64_t>& remaining) {
    constexpr std::uint64_t kLengthPrefixSize = sizeof(std::uint32_t);
    if (remaining && *remaining < kLengthPrefixSize) {
        throw std::runtime_error("pthash bimap string length is truncated");
    }
    const auto length = read_pod<std::uint32_t>(in);
    if (remaining) {
        *remaining -= kLengthPrefixSize;
        if (length > *remaining) {
            throw std::runtime_error("pthash bimap string exceeds remaining payload");
        }
    }
    auto value = remaining ? read_string(in, static_cast<std::size_t>(length))
                           : read_string_incremental(in, static_cast<std::size_t>(length));
    if (remaining) {
        *remaining -= length;
    }
    return value;
}

inline void validate_pthash_id_width(std::uint8_t width) {
    if (width != static_cast<std::uint8_t>(PthashIdWidth::U8) &&
        width != static_cast<std::uint8_t>(PthashIdWidth::U16) &&
        width != static_cast<std::uint8_t>(PthashIdWidth::U32)) {
        throw std::runtime_error("invalid pthash bimap id width");
    }
}

struct PthashLoadedPayload {
    std::uint8_t width = 0;
    std::uint64_t seed = 0;
    std::vector<std::string> values;
};

// Parses and validates the shared file header (magic, version, hash
// algorithm, id width, seed, and the length-prefixed value list) used by
// both PthashBimap::load() overloads.
inline PthashLoadedPayload read_pthash_payload(std::istream& in) {
    std::string magic(kPthashFileMagic.size(), '\0');
    in.read(magic.data(), static_cast<std::streamsize>(magic.size()));
    if (!in || magic != kPthashFileMagic) {
        throw std::runtime_error("invalid pthash bimap file magic");
    }
    const auto version = read_pod<std::uint32_t>(in);
    if (version != kPthashFormatVersion) {
        throw std::runtime_error("unsupported pthash bimap format version");
    }
    if (read_pod<std::uint8_t>(in) != kPthashHashAlgorithm) {
        throw std::runtime_error("incompatible pthash bimap hash algorithm");
    }

    PthashLoadedPayload payload;
    payload.width = read_pod<std::uint8_t>(in);
    validate_pthash_id_width(payload.width);
    payload.seed = read_pod<std::uint64_t>(in);
    const auto count = read_pod<std::uint32_t>(in);

    auto remaining = remaining_bytes(in);
    constexpr std::uint64_t kMinimumSerializedEntrySize = sizeof(std::uint32_t);
    if (remaining && count > *remaining / kMinimumSerializedEntrySize) {
        throw std::runtime_error("pthash bimap entry count exceeds remaining payload");
    }

    constexpr std::size_t kMaximumInitialReserve = 65536;
    payload.values.reserve(std::min<std::size_t>(count, kMaximumInitialReserve));
    for (std::uint32_t i = 0; i < count; ++i) {
        payload.values.push_back(read_bounded_string(in, remaining));
    }
    return payload;
}

inline std::string trim_ascii(std::string_view value) {
    std::size_t begin = 0;
    std::size_t end = value.size();
    while (begin < end && static_cast<unsigned char>(value[begin]) <= 0x20) {
        ++begin;
    }
    while (end > begin && static_cast<unsigned char>(value[end - 1]) <= 0x20) {
        --end;
    }
    return std::string(value.substr(begin, end - begin));
}

inline void skip_json_ws(std::istream& in) {
    while (true) {
        const int ch = in.peek();
        if (ch == EOF) {
            return;
        }
        if (static_cast<unsigned char>(ch) > 0x20) {
            return;
        }
        in.get();
    }
}

inline unsigned read_json_hex_quad(std::istream& in) {
    char hex[4];
    if (!in.read(hex, 4)) {
        throw std::runtime_error("invalid JSON unicode escape");
    }
    unsigned value = 0;
    for (char digit : hex) {
        value <<= 4U;
        if (digit >= '0' && digit <= '9') {
            value |= static_cast<unsigned>(digit - '0');
        } else if (digit >= 'a' && digit <= 'f') {
            value |= static_cast<unsigned>(digit - 'a' + 10);
        } else if (digit >= 'A' && digit <= 'F') {
            value |= static_cast<unsigned>(digit - 'A' + 10);
        } else {
            throw std::runtime_error("invalid JSON unicode escape");
        }
    }
    return value;
}

inline void append_utf8(std::string& out, unsigned codepoint) {
    if (codepoint <= 0x7FU) {
        out.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7FFU) {
        out.push_back(static_cast<char>(0xC0U | (codepoint >> 6U)));
        out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    } else if (codepoint <= 0xFFFFU) {
        out.push_back(static_cast<char>(0xE0U | (codepoint >> 12U)));
        out.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    } else {
        out.push_back(static_cast<char>(0xF0U | (codepoint >> 18U)));
        out.push_back(static_cast<char>(0x80U | ((codepoint >> 12U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    }
}

inline std::string parse_json_string(std::istream& in) {
    if (in.get() != '"') {
        throw std::runtime_error("expected JSON string");
    }
    std::string out;
    while (true) {
        const int ch = in.get();
        if (ch == EOF) {
            throw std::runtime_error("unterminated JSON string");
        }
        if (ch == '"') {
            return out;
        }
        if (ch != '\\') {
            if (static_cast<unsigned char>(ch) < 0x20) {
                throw std::runtime_error("unescaped control character in JSON string");
            }
            out.push_back(static_cast<char>(ch));
            continue;
        }
        const int esc = in.get();
        if (esc == EOF) {
            throw std::runtime_error("unterminated JSON escape");
        }
        switch (esc) {
            case '"':
            case '\\':
            case '/':
                out.push_back(static_cast<char>(esc));
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'u': {
                unsigned codepoint = read_json_hex_quad(in);
                if (codepoint >= 0xD800U && codepoint <= 0xDBFFU) {
                    if (in.get() != '\\' || in.get() != 'u') {
                        throw std::runtime_error("JSON high surrogate is missing a low surrogate");
                    }
                    const unsigned low = read_json_hex_quad(in);
                    if (low < 0xDC00U || low > 0xDFFFU) {
                        throw std::runtime_error("invalid JSON low surrogate");
                    }
                    codepoint = 0x10000U + ((codepoint - 0xD800U) << 10U) + (low - 0xDC00U);
                } else if (codepoint >= 0xDC00U && codepoint <= 0xDFFFU) {
                    throw std::runtime_error("unexpected JSON low surrogate");
                }
                append_utf8(out, codepoint);
                break;
            }
            default:
                throw std::runtime_error("unsupported JSON escape");
        }
    }
}

inline std::vector<std::string> parse_json_string_array_body(std::istream& in) {
    std::vector<std::string> values;
    skip_json_ws(in);
    if (in.peek() == ']') {
        in.get();
        return values;
    }
    while (true) {
        skip_json_ws(in);
        values.push_back(parse_json_string(in));
        skip_json_ws(in);
        const int ch = in.get();
        if (ch == ']') {
            break;
        }
        if (ch != ',') {
            throw std::runtime_error("expected ',' or ']' in JSON array");
        }
    }
    return values;
}

inline void skip_utf8_bom(std::istream& in) {
    if (in.peek() != 0xEF) {
        return;
    }
    in.get();
    if (in.get() != 0xBB || in.get() != 0xBF) {
        throw std::runtime_error("invalid UTF-8 byte order mark");
    }
}

// Reads one CSV record, which spans several lines while a quoted field is open.
inline bool read_csv_record(std::istream& in, std::string& record) {
    if (!std::getline(in, record)) {
        return false;
    }
    auto quotes = std::count(record.begin(), record.end(), '"');
    std::string line;
    while (quotes % 2 != 0 && std::getline(in, line)) {
        quotes += std::count(line.begin(), line.end(), '"');
        record.push_back('\n');
        record += line;
    }
    return true;
}

inline std::vector<std::string> parse_json_string_array(std::istream& in) {
    skip_utf8_bom(in);
    skip_json_ws(in);
    const int first = in.peek();
    if (first == '[') {
        in.get();
        auto values = parse_json_string_array_body(in);
        skip_json_ws(in);
        if (in.peek() != EOF) {
            throw std::runtime_error("unexpected trailing bytes after JSON array");
        }
        return values;
    }

    if (first != '{') {
        throw std::runtime_error("expected JSON array or object");
    }
    in.get();
    while (true) {
        skip_json_ws(in);
        if (in.peek() == '}') {
            break;
        }
        const auto key = parse_json_string(in);
        skip_json_ws(in);
        if (in.get() != ':') {
            throw std::runtime_error("expected ':' in JSON object");
        }
        skip_json_ws(in);
        if (key == "values") {
            if (in.get() != '[') {
                throw std::runtime_error("expected '[' after values key");
            }
            auto values = parse_json_string_array_body(in);
            skip_json_ws(in);
            if (in.peek() == ',') {
                in.get();
                skip_json_ws(in);
                if (in.peek() != '}') {
                    throw std::runtime_error("unexpected extra fields after values array");
                }
            }
            if (in.get() != '}') {
                throw std::runtime_error("expected closing '}' after values array");
            }
            skip_json_ws(in);
            if (in.peek() != EOF) {
                throw std::runtime_error("unexpected trailing bytes after JSON object");
            }
            return values;
        }
        throw std::runtime_error("unsupported JSON object: expected only 'values'");
    }
    throw std::runtime_error("JSON object did not contain 'values'");
}

inline std::vector<std::string> parse_csv_row(std::string_view line) {
    std::vector<std::string> fields;
    std::string current;
    bool in_quotes = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (in_quotes) {
            if (ch == '"') {
                if (i + 1 < line.size() && line[i + 1] == '"') {
                    current.push_back('"');
                    ++i;
                } else {
                    in_quotes = false;
                }
            } else {
                current.push_back(ch);
            }
            continue;
        }
        if (ch == ',') {
            fields.push_back(std::move(current));
            current.clear();
        } else if (ch == '"') {
            in_quotes = true;
        } else {
            current.push_back(ch);
        }
    }
    if (in_quotes) {
        throw std::runtime_error("unterminated quoted CSV field");
    }
    fields.push_back(std::move(current));
    return fields;
}

inline std::vector<std::string> parse_csv_column(std::istream& in,
                                                 std::optional<std::string_view> column_name,
                                                 std::size_t column_index,
                                                 bool has_header) {
    if (column_name.has_value() && !has_header) {
        throw std::invalid_argument("a CSV column name needs a header row; use a column index");
    }
    std::vector<std::string> values;
    std::string line;
    bool first_line = true;
    std::size_t resolved_index = column_index;

    skip_utf8_bom(in);
    while (read_csv_record(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        auto row = parse_csv_row(line);
        if (first_line && has_header) {
            if (column_name.has_value()) {
                bool found = false;
                for (std::size_t i = 0; i < row.size(); ++i) {
                    if (trim_ascii(row[i]) == *column_name) {
                        resolved_index = i;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    throw std::runtime_error("CSV column name not found");
                }
            } else if (resolved_index >= row.size()) {
                throw std::runtime_error("CSV column index out of range");
            }
            first_line = false;
            continue;
        }
        first_line = false;
        if (resolved_index >= row.size()) {
            throw std::runtime_error("CSV row is missing requested column");
        }
        const auto value = trim_ascii(row[resolved_index]);
        if (!value.empty()) {
            values.push_back(value);
        }
    }
    return values;
}

constexpr PthashIdWidth select_pthash_id_width(std::size_t size) {
    if (size <= static_cast<std::size_t>(std::numeric_limits<std::uint8_t>::max()) + 1U) {
        return PthashIdWidth::U8;
    }
    if (size <= static_cast<std::size_t>(std::numeric_limits<std::uint16_t>::max()) + 1ULL) {
        return PthashIdWidth::U16;
    }
    return PthashIdWidth::U32;
}

#if defined(STRING_BIMAP_HAS_PTHASH)
#if defined(STRING_BIMAP_PTHASH_V2)
struct pthash_string_view_hash_128 {
    using hash_type = pthash::hash128;

    static inline hash_type hash(std::string_view value, std::uint64_t seed) {
        return {pthash::MurmurHash2_64(value.data(), value.size(), seed),
                pthash::MurmurHash2_64(value.data(), value.size(), ~seed)};
    }

    static inline hash_type hash(const std::string& value, std::uint64_t seed) {
        return hash(std::string_view(value), seed);
    }
};

using PthashFunction =
    pthash::single_phf<pthash_string_view_hash_128, pthash::dictionary_dictionary, true>;
#else
struct pthash_string_view_xxhash_128 {
    using hash_type = pthash::hash128;

    static inline hash_type hash(std::string_view value, std::uint64_t seed) {
        return XXH128(value.data(), value.size(), seed);
    }

    static inline hash_type hash(const std::string& value, std::uint64_t seed) {
        return XXH128(value.data(), value.size(), seed);
    }
};

using PthashFunction =
    pthash::single_phf<pthash_string_view_xxhash_128, pthash::range_bucketer,
                       pthash::dictionary_dictionary, true>;
#endif
#endif

}  // namespace detail

class PthashBimap {
public:
    PthashBimap() = default;

    explicit PthashBimap(const std::vector<std::string>& values,
                         const PthashBuildOptions& options = {}) {
        rebuild(values, options);
    }

    explicit PthashBimap(const std::vector<std::string_view>& values,
                         const PthashBuildOptions& options = {}) {
        rebuild(values, options);
    }

    template <class InputIt>
    PthashBimap(InputIt first, InputIt last, const PthashBuildOptions& options = {}) {
        rebuild(first, last, options);
    }

    [[nodiscard]] static std::vector<std::string> load_values_from_json_array(std::istream& in) {
        return detail::parse_json_string_array(in);
    }

    [[nodiscard]] static std::vector<std::string> load_values_from_json_array_file(const std::string& path) {
        std::ifstream in(path);
        if (!in) {
            throw std::runtime_error("failed to open JSON array file");
        }
        return load_values_from_json_array(in);
    }

    [[nodiscard]] static std::vector<std::string> load_values_from_csv(
        std::istream& in, std::optional<std::string_view> column_name = std::nullopt,
        std::size_t column_index = 0, bool has_header = true) {
        return detail::parse_csv_column(in, column_name, column_index, has_header);
    }

    [[nodiscard]] static std::vector<std::string> load_values_from_csv_file(
        const std::string& path, std::optional<std::string_view> column_name = std::nullopt,
        std::size_t column_index = 0, bool has_header = true) {
        std::ifstream in(path);
        if (!in) {
            throw std::runtime_error("failed to open CSV file");
        }
        return load_values_from_csv(in, column_name, column_index, has_header);
    }

    static PthashBimap from_json_array(std::istream& in, const PthashBuildOptions& options = {}) {
        return PthashBimap(load_values_from_json_array(in), options);
    }

    static PthashBimap from_json_array_file(const std::string& path,
                                            const PthashBuildOptions& options = {}) {
        return PthashBimap(load_values_from_json_array_file(path), options);
    }

    static PthashBimap from_csv(std::istream& in, std::optional<std::string_view> column_name = std::nullopt,
                                std::size_t column_index = 0, bool has_header = true,
                                const PthashBuildOptions& options = {}) {
        return PthashBimap(load_values_from_csv(in, column_name, column_index, has_header), options);
    }

    static PthashBimap from_csv_file(const std::string& path,
                                     std::optional<std::string_view> column_name = std::nullopt,
                                     std::size_t column_index = 0, bool has_header = true,
                                     const PthashBuildOptions& options = {}) {
        return PthashBimap(load_values_from_csv_file(path, column_name, column_index, has_header),
                           options);
    }

    [[nodiscard]] static constexpr bool available() noexcept {
#if defined(STRING_BIMAP_HAS_PTHASH)
        return true;
#else
        return false;
#endif
    }

    [[nodiscard]] static constexpr PthashIdWidth required_id_width(std::size_t size) noexcept {
        return detail::select_pthash_id_width(size);
    }

    template <class InputIt>
    void rebuild(InputIt first, InputIt last, const PthashBuildOptions& options = {}) {
        std::vector<std::string> values;
        for (auto it = first; it != last; ++it) {
            values.emplace_back(*it);
        }
        rebuild(values, options);
    }

    void rebuild(const std::vector<std::string_view>& values, const PthashBuildOptions& options = {}) {
        std::vector<std::string> owned;
        owned.reserve(values.size());
        for (const auto value : values) {
            owned.emplace_back(value);
        }
        rebuild(owned, options);
    }

    void rebuild(const std::vector<std::string>& values, const PthashBuildOptions& options = {}) {
#if !defined(STRING_BIMAP_HAS_PTHASH)
        (void)values;
        (void)options;
        throw std::logic_error("PthashBimap requires STRING_BIMAP_HAS_PTHASH");
#else
        PthashBimap next;
        next.build_from_values(values, options);
        *this = std::move(next);
#endif
    }

    [[nodiscard]] std::size_t size() const noexcept {
        return strings_by_id_.size();
    }

    [[nodiscard]] bool empty() const noexcept {
        return strings_by_id_.empty();
    }

    [[nodiscard]] PthashIdWidth id_width() const noexcept {
        return id_width_;
    }

    [[nodiscard]] std::size_t id_width_bytes() const noexcept {
        return static_cast<std::size_t>(id_width_);
    }

    [[nodiscard]] PthashIdInfo id_info() const noexcept {
        return PthashIdInfo{
            id_width_,
            id_width_bytes(),
            max_id(),
            size(),
        };
    }

    [[nodiscard]] bool fits_in_uint8() const noexcept {
        return id_width_ == PthashIdWidth::U8;
    }

    [[nodiscard]] bool fits_in_uint16() const noexcept {
        return id_width_ == PthashIdWidth::U8 || id_width_ == PthashIdWidth::U16;
    }

    [[nodiscard]] bool fits_in_uint32() const noexcept {
        return true;
    }

    template <class Id>
    [[nodiscard]] bool can_represent_ids_as() const noexcept {
        static_assert(std::is_integral_v<Id> && std::is_unsigned_v<Id>, "Id must be an unsigned integer");
        if constexpr (sizeof(Id) >= sizeof(std::size_t)) {
            return true;
        } else {
            return size() <= static_cast<std::size_t>(std::numeric_limits<Id>::max()) + 1U;
        }
    }

    [[nodiscard]] std::uint64_t seed() const noexcept {
        return seed_;
    }

    [[nodiscard]] std::uint32_t max_id() const noexcept {
        return empty() ? 0U : static_cast<std::uint32_t>(size() - 1U);
    }

    [[nodiscard]] std::optional<StringId> find(std::string_view value) const noexcept {
#if !defined(STRING_BIMAP_HAS_PTHASH)
        (void)value;
        return std::nullopt;
#else
        if (strings_by_id_.empty()) {
            return std::nullopt;
        }
        const auto candidate = mphf_(value);
        if (candidate >= strings_by_id_.size()) {
            return std::nullopt;
        }
        if (strings_by_id_[candidate] != value) {
            return std::nullopt;
        }
        return static_cast<StringId>(candidate);
#endif
    }

    [[nodiscard]] bool contains(std::string_view value) const noexcept {
        return find(value).has_value();
    }

    [[nodiscard]] bool contains_id(StringId id) const noexcept {
        return id < size();
    }

    template <class Id>
    [[nodiscard]] std::optional<Id> find_as(std::string_view value) const noexcept {
        static_assert(std::is_integral_v<Id> && std::is_unsigned_v<Id>, "Id must be an unsigned integer");
        const auto id = find(value);
        if (!id.has_value()) {
            return std::nullopt;
        }
        if (*id > static_cast<StringId>(std::numeric_limits<Id>::max())) {
            return std::nullopt;
        }
        return static_cast<Id>(*id);
    }

    [[nodiscard]] std::optional<PthashCompactId> find_compact(std::string_view value) const noexcept {
        const auto id = find(value);
        if (!id.has_value()) {
            return std::nullopt;
        }
        return compact_id_for(*id);
    }

    [[nodiscard]] std::optional<PthashCompactId> compact_id_for(StringId id) const noexcept {
        if (id >= size()) {
            return std::nullopt;
        }
        switch (id_width_) {
            case PthashIdWidth::U8:
                return PthashCompactId{static_cast<std::uint8_t>(id)};
            case PthashIdWidth::U16:
                return PthashCompactId{static_cast<std::uint16_t>(id)};
            case PthashIdWidth::U32:
                return PthashCompactId{static_cast<std::uint32_t>(id)};
        }
        return std::nullopt;
    }

    [[nodiscard]] static StringId widen_compact_id(const PthashCompactId& id) noexcept {
        return std::visit([](auto value) { return static_cast<StringId>(value); }, id);
    }

    [[nodiscard]] std::string_view by_id(StringId id) const noexcept {
        return id < strings_by_id_.size() ? strings_by_id_[id] : std::string_view{};
    }

    [[nodiscard]] std::optional<std::string_view> try_by_id(StringId id) const noexcept {
        if (!contains_id(id)) {
            return std::nullopt;
        }
        return strings_by_id_[id];
    }

    [[nodiscard]] std::string_view at(StringId id) const {
        const auto value = try_by_id(id);
        if (!value.has_value()) {
            throw std::out_of_range("PthashBimap id out of range");
        }
        return *value;
    }

    [[nodiscard]] std::string_view by_compact_id(const PthashCompactId& id) const noexcept {
        return by_id(widen_compact_id(id));
    }

    [[nodiscard]] std::optional<std::string_view> try_by_compact_id(
        const PthashCompactId& id) const noexcept {
        return try_by_id(widen_compact_id(id));
    }

    template <class Id>
    [[nodiscard]] std::string_view by_id(Id id) const noexcept {
        static_assert(std::is_integral_v<Id>, "Id must be an integer");
        if constexpr (std::is_signed_v<Id>) {
            if (id < 0) {
                return {};
            }
        }
        if (static_cast<std::uintmax_t>(id) >= size()) {
            return {};
        }
        return by_id(static_cast<StringId>(id));
    }

    [[nodiscard]] const std::vector<std::string>& strings() const noexcept {
        return strings_by_id_;
    }

    [[nodiscard]] PthashBimapMemoryUsage memory_usage() const noexcept {
        PthashBimapMemoryUsage usage;
        usage.bookkeeping_bytes = sizeof(*this);
        usage.string_vector_bytes = strings_by_id_.capacity() * sizeof(std::string);
        for (const auto& value : strings_by_id_) {
            usage.string_bytes += value.capacity();
        }
#if defined(STRING_BIMAP_HAS_PTHASH)
        usage.mph_bytes = static_cast<std::size_t>((mphf_.num_bits() + 7U) / 8U);
#endif
        return usage;
    }

    void save(std::ostream& out) const {
        if (strings_by_id_.size() > std::numeric_limits<std::uint32_t>::max()) {
            throw std::length_error("pthash bimap exceeds the file format cardinality limit");
        }
        detail::write_bytes(out, detail::kPthashFileMagic.data(), detail::kPthashFileMagic.size());
        detail::write_pod(out, detail::kPthashFormatVersion);
        detail::write_pod(out, detail::kPthashHashAlgorithm);
        detail::write_pod(out, static_cast<std::uint8_t>(id_width_));
        detail::write_pod(out, seed_);
        detail::write_pod(out, static_cast<std::uint32_t>(strings_by_id_.size()));
        for (const auto& value : strings_by_id_) {
            detail::write_string(out, value);
        }
    }

    void save(const std::string& path) const {
        detail::write_file_transactionally(path, [&](std::ostream& out) { save(out); });
#if defined(STRING_BIMAP_HAS_PTHASH)
        save_native_sidecar(path);
#endif
    }

    [[nodiscard]] static PthashBimap load(std::istream& in) {
        auto payload = detail::read_pthash_payload(in);

        PthashBuildOptions options;
        options.initial_seed = payload.seed;
        options.max_seed_attempts = 1;

        PthashBimap bimap(payload.values, options);
        if (static_cast<std::uint8_t>(bimap.id_width_) != payload.width) {
            throw std::runtime_error("pthash bimap id-width mismatch during load");
        }
        return bimap;
    }

    [[nodiscard]] static PthashBimap load(const std::string& path) {
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            throw std::runtime_error("failed to open pthash bimap input file");
        }
        auto payload = detail::read_pthash_payload(in);

        PthashBimap bimap;
        bimap.strings_by_id_ = std::move(payload.values);
        bimap.id_width_ = static_cast<PthashIdWidth>(payload.width);
        bimap.seed_ = payload.seed;

#if defined(STRING_BIMAP_HAS_PTHASH)
        if (!bimap.try_load_native_sidecar(path)) {
            PthashBuildOptions options;
            options.initial_seed = payload.seed;
            options.max_seed_attempts = 1;
            bimap.build_from_id_order_strings(options);
        }
#else
        throw std::logic_error("PthashBimap requires STRING_BIMAP_HAS_PTHASH");
#endif

        if (static_cast<std::uint8_t>(bimap.id_width_) != payload.width) {
            throw std::runtime_error("pthash bimap id-width mismatch during load");
        }
        return bimap;
    }

private:
#if defined(STRING_BIMAP_HAS_PTHASH)
    // The sidecar is the serialized MPHF followed by a magic and a checksum over
    // the hash algorithm, the string table, and the payload. PTHash's loader
    // trusts the sizes it reads, so nothing is deserialized until this matches.
    // The checksum detects damage and staleness; it is not tamper protection.
    static constexpr std::string_view kSidecarMagic = "SBPHFCK1";
    static constexpr std::size_t kSidecarTrailerSize = 8 + sizeof(std::uint64_t);

    [[nodiscard]] std::uint64_t sidecar_checksum(std::string_view payload) const noexcept {
        const auto algorithm = static_cast<char>(detail::kPthashHashAlgorithm);
        auto hash = detail::fnv1a(std::string_view(&algorithm, 1));
        for (const auto& value : strings_by_id_) {
            const std::uint64_t size = value.size();
            detail::for_each_serialized_byte(size, [&](unsigned char byte) {
                const auto encoded = static_cast<char>(byte);
                hash = detail::fnv1a(std::string_view(&encoded, 1), hash);
            });
            hash = detail::fnv1a(value, hash);
        }
        return detail::fnv1a(payload, hash);
    }

    void save_native_sidecar(const std::string& path) const {
        const auto sidecar = detail::native_pthash_sidecar_path(path);
        std::error_code ec;
        if (strings_by_id_.empty()) {
            std::filesystem::remove(sidecar, ec);
            return;
        }
        std::ostringstream serialized(std::ios::binary);
        essentials::generic_saver saver(serialized);
        saver.visit(mphf_);
        const std::string payload = serialized.str();
        try {
            detail::write_file_transactionally(sidecar, [&](std::ostream& out) {
                detail::write_bytes(out, payload.data(), payload.size());
                detail::write_bytes(out, kSidecarMagic.data(), kSidecarMagic.size());
                detail::write_pod(out, sidecar_checksum(payload));
            });
        } catch (...) {
            std::filesystem::remove(sidecar, ec);
            throw;
        }
    }

    [[nodiscard]] bool try_load_native_sidecar(const std::string& path) {
        const auto sidecar = detail::native_pthash_sidecar_path(path);
        detail::PthashFunction loaded;
        try {
            std::ifstream in(sidecar, std::ios::binary);
            if (!in) {
                return false;
            }
            std::string payload((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
            if (payload.size() < kSidecarTrailerSize) {
                return false;
            }
            const auto payload_size = payload.size() - kSidecarTrailerSize;
            std::istringstream trailer(payload.substr(payload_size), std::ios::binary);
            std::string magic(kSidecarMagic.size(), '\0');
            trailer.read(magic.data(), static_cast<std::streamsize>(magic.size()));
            const auto checksum = detail::read_pod<std::uint64_t>(trailer);
            payload.resize(payload_size);
            if (magic != kSidecarMagic || checksum != sidecar_checksum(payload)) {
                return false;
            }
            std::istringstream serialized(payload, std::ios::binary);
            essentials::generic_loader loader(serialized);
            loader.visit(loaded);
        } catch (...) {
            return false;
        }
        if (loaded.num_keys() != strings_by_id_.size()) {
            return false;
        }
        mphf_ = std::move(loaded);
        return validate_loaded_native_index();
    }

    [[nodiscard]] bool validate_loaded_native_index() const {
        if (strings_by_id_.empty()) {
            return true;
        }
        for (std::size_t id = 0; id < strings_by_id_.size(); ++id) {
            const auto candidate = static_cast<std::size_t>(mphf_(strings_by_id_[id]));
            if (candidate != id) {
                return false;
            }
        }
        return true;
    }

    void build_from_id_order_strings(const PthashBuildOptions& options) {
        if (strings_by_id_.empty()) {
            mphf_ = detail::PthashFunction{};
            id_width_ = PthashIdWidth::U8;
            seed_ = options.initial_seed;
            return;
        }
        std::vector<std::string> canonical = strings_by_id_;
        std::sort(canonical.begin(), canonical.end());
        canonical.erase(std::unique(canonical.begin(), canonical.end()), canonical.end());
        if (canonical.size() != strings_by_id_.size()) {
            throw std::runtime_error("stored pthash bimap strings are not unique");
        }
        build_native_index(canonical, options);

        std::vector<std::string> reordered(strings_by_id_.size());
        for (const auto& value : canonical) {
            const auto id = static_cast<std::size_t>(mphf_(value));
            if (id >= reordered.size()) {
                throw std::runtime_error("pthash produced out-of-range id");
            }
            reordered[id] = value;
        }
        if (reordered != strings_by_id_) {
            throw std::runtime_error("stored pthash bimap strings do not match deterministic ids");
        }
    }

    void build_native_index(const std::vector<std::string>& canonical, const PthashBuildOptions& options) {
        seed_ = options.initial_seed;
        id_width_ = detail::select_pthash_id_width(canonical.size());
        if (canonical.empty()) {
            mphf_ = detail::PthashFunction{};
            return;
        }

        pthash::build_configuration config;
#if defined(STRING_BIMAP_PTHASH_V2)
        config.c = options.lambda;
        config.alpha = 0.98;
        config.minimal_output = true;
        config.verbose_output = false;
#else
        config.lambda = options.lambda;
        config.minimal = true;
        config.verbose = false;
#endif
        config.num_threads = 1;

        bool built = false;
        std::uint64_t candidate_seed = options.initial_seed;
        for (std::uint64_t attempt = 0; attempt < options.max_seed_attempts; ++attempt, ++candidate_seed) {
            config.seed = candidate_seed;
            detail::PthashFunction candidate;
            try {
                candidate.build_in_internal_memory(canonical.begin(), canonical.size(), config);
                mphf_ = std::move(candidate);
                seed_ = candidate_seed;
                built = true;
                break;
            } catch (const pthash::seed_runtime_error&) {
            }
        }
        if (!built) {
            throw std::runtime_error("failed to build deterministic pthash function");
        }
    }

    void build_from_values(const std::vector<std::string>& values, const PthashBuildOptions& options) {
        std::vector<std::string> canonical(values.begin(), values.end());
        std::sort(canonical.begin(), canonical.end());
        canonical.erase(std::unique(canonical.begin(), canonical.end()), canonical.end());
        canonical.erase(std::remove(canonical.begin(), canonical.end(), std::string{}), canonical.end());

        strings_by_id_.clear();
        build_native_index(canonical, options);

        strings_by_id_.assign(canonical.size(), std::string{});
        std::vector<bool> assigned(canonical.size(), false);
        for (const auto& value : canonical) {
            const auto id = static_cast<std::size_t>(mphf_(value));
            if (id >= strings_by_id_.size()) {
                throw std::runtime_error("pthash produced out-of-range id");
            }
            if (assigned[id]) {
                throw std::runtime_error("pthash produced duplicate id");
            }
            strings_by_id_[id] = value;
            assigned[id] = true;
        }
    }

    detail::PthashFunction mphf_{};
#endif
    std::vector<std::string> strings_by_id_;
    std::uint64_t seed_ = 0;
    PthashIdWidth id_width_ = PthashIdWidth::U8;
};

}  // namespace string_bimap
