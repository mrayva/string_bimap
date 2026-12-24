#if defined(__unix__) || defined(__APPLE__)
#include <sys/resource.h>
#include <csignal>
#endif
#include "common.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>

#include <string_bimap/pthash_bimap.hpp>

namespace {

using string_bimap::PthashBimap;
using string_bimap::PthashBuildOptions;
using string_bimap::PthashIdWidth;
using string_bimap_test::expect;

bool pthash_load_throws(const std::string& bytes) {
    std::istringstream in(bytes, std::ios::binary);
    try {
        (void)PthashBimap::load(in);
        return false;
    } catch (const std::exception&) {
        return true;
    }
}

std::string make_pthash_header(std::uint8_t width, std::uint64_t seed, std::uint32_t count) {
    std::ostringstream out(std::ios::binary);
    string_bimap::detail::write_bytes(out, string_bimap::detail::kPthashFileMagic.data(),
                                      string_bimap::detail::kPthashFileMagic.size());
    string_bimap::detail::write_pod(out, string_bimap::detail::kPthashFormatVersion);
    string_bimap::detail::write_pod(out, string_bimap::detail::kPthashHashAlgorithm);
    string_bimap::detail::write_pod(out, width);
    string_bimap::detail::write_pod(out, seed);
    string_bimap::detail::write_pod(out, count);
    return out.str();
}

void test_basic_lookup_and_reverse() {
    const std::vector<std::string> values = {
        "Common Stock",
        "Mutual Fund",
        "Depositary Receipt",
        "Bond",
        "ETF",
        "RIGHT",
    };

    PthashBimap bimap(values);
    expect(!bimap.empty(), "pthash bimap should build");
    expect(bimap.size() == values.size(), "pthash bimap should preserve cardinality");
    expect(bimap.id_width() == PthashIdWidth::U8, "small sets should use uint8 ids");
    expect(bimap.fits_in_uint8(), "small sets should report uint8 fit");
    expect(bimap.fits_in_uint16(), "small sets should report uint16 fit");
    expect(bimap.can_represent_ids_as<std::uint8_t>(), "small sets should fit in uint8_t");
    expect(bimap.max_id() == values.size() - 1, "max_id should match dense cardinality");

    const auto info = bimap.id_info();
    expect(info.width == PthashIdWidth::U8, "id_info should expose width");
    expect(info.width_bytes == 1, "id_info should expose width bytes");
    expect(info.cardinality == values.size(), "id_info should expose cardinality");
    expect(bimap.contains("ETF"), "contains should report live members");
    expect(!bimap.contains("missing"), "contains should reject non-members");
    expect(bimap.contains_id(0), "contains_id should accept dense ids");
    expect(!bimap.contains_id(9999), "contains_id should reject invalid ids");

    for (const auto& value : values) {
        const auto id = bimap.find(value);
        expect(id.has_value(), "live value should resolve to an id");
        expect(bimap.by_id(*id) == value, "reverse lookup should round-trip");
        expect(bimap.try_by_id(*id).value() == value, "try_by_id should round-trip");
        expect(bimap.at(*id) == value, "at should round-trip");
        const auto compact = bimap.find_compact(value);
        expect(compact.has_value(), "compact lookup should succeed");
        expect(std::holds_alternative<std::uint8_t>(*compact), "small sets should return uint8 compact ids");
        expect(PthashBimap::widen_compact_id(*compact) == *id, "compact ids should widen losslessly");
        expect(bimap.by_compact_id(*compact) == value, "compact reverse lookup should round-trip");
        expect(bimap.try_by_compact_id(*compact).value() == value,
               "try_by_compact_id should round-trip");
    }

    expect(!bimap.find("missing").has_value(), "non-members should be rejected");
    expect(bimap.by_id(9999).empty(), "invalid reverse lookup should return empty view");
    expect(!bimap.try_by_id(9999).has_value(), "try_by_id should reject invalid ids");
    expect(!bimap.compact_id_for(9999).has_value(), "invalid ids should not compact");

    bool threw = false;
    try {
        (void)bimap.at(9999);
    } catch (const std::out_of_range&) {
        threw = true;
    }
    expect(threw, "at should throw on invalid ids");
}

void test_deterministic_ids_ignore_input_order_and_duplicates() {
    const std::vector<std::string> left = {
        "TERM",
        "REV",
        "LOC",
        "DIP",
        "REV",
        "TERM",
    };
    const std::vector<std::string> right = {
        "DIP",
        "LOC",
        "REV",
        "TERM",
    };

    PthashBimap a(left);
    PthashBimap b(right);

    expect(a.size() == 4, "duplicates should be removed deterministically");
    expect(a.size() == b.size(), "same set should rebuild to same cardinality");
    expect(a.seed() == b.seed(), "same set should converge on the same seed");

    for (const auto& value : right) {
        expect(a.find(value) == b.find(value), "same set should get same ids across sessions");
    }

    PthashBimap with_empty(std::vector<std::string>{"", "TERM", ""});
    expect(with_empty.size() == 1, "empty strings should be discarded");
    expect(!with_empty.find("").has_value(), "empty strings should not be members");
}

void test_required_id_width_thresholds() {
    expect(PthashBimap::required_id_width(0) == PthashIdWidth::U8, "empty sets fit in uint8");
    expect(PthashBimap::required_id_width(256) == PthashIdWidth::U8, "256 values fit in uint8");
    expect(PthashBimap::required_id_width(257) == PthashIdWidth::U16, "257 values require uint16");
    expect(PthashBimap::required_id_width(65536) == PthashIdWidth::U16, "65536 values fit in uint16");
    expect(PthashBimap::required_id_width(65537) == PthashIdWidth::U32, "65537 values require uint32");
}

void test_find_as_and_round_trip_persistence() {
    std::vector<std::string> values;
    for (int i = 0; i < 300; ++i) {
        values.push_back("key_" + std::to_string(i));
    }

    PthashBuildOptions options;
    options.initial_seed = 0;
    options.max_seed_attempts = 4096;

    PthashBimap built(values, options);
    expect(built.id_width() == PthashIdWidth::U16, "300 values should use uint16 ids");
    expect(!built.fits_in_uint8(), "300 values should not fit in uint8");
    expect(built.fits_in_uint16(), "300 values should fit in uint16");
    expect(built.can_represent_ids_as<std::uint16_t>(), "300 values should fit in uint16_t");

    const auto compact_id = built.find_as<std::uint16_t>("key_42");
    expect(compact_id.has_value(), "typed lookup should succeed");
    expect(built.by_id(*compact_id) == "key_42", "typed reverse lookup should round-trip");
    const auto compact_variant = built.compact_id_for(*compact_id);
    expect(compact_variant.has_value(), "compact_id_for should succeed");
    expect(std::holds_alternative<std::uint16_t>(*compact_variant), "300 values should yield uint16 compact ids");

    std::stringstream buffer(std::ios::in | std::ios::out | std::ios::binary);
    built.save(buffer);
    buffer.seekg(0);

    const auto restored = PthashBimap::load(buffer);
    expect(restored.size() == built.size(), "load should preserve size");
    expect(restored.id_width() == built.id_width(), "load should preserve id width");
    expect(restored.seed() == built.seed(), "load should preserve deterministic seed");

    for (const auto& value : values) {
        expect(built.find(value) == restored.find(value), "load should preserve ids");
    }
}

void test_native_file_sidecar_round_trip() {
    const std::string path = "/tmp/string_bimap_pthash_bimap_test.bin";
    const std::string native_sidecar = path + ".native.pthash";
    std::filesystem::remove(path);
    std::filesystem::remove(native_sidecar);

    std::vector<std::string> values;
    for (int i = 0; i < 64; ++i) {
        values.push_back("value_" + std::to_string(i));
    }

    PthashBimap built(values);
    built.save(path);
    expect(std::filesystem::exists(path), "logical pthash file should be written");
    expect(std::filesystem::exists(native_sidecar), "native pthash sidecar should be written");

    const auto restored = PthashBimap::load(path);
    expect(restored.size() == built.size(), "native sidecar load should preserve size");
    for (const auto& value : values) {
        expect(restored.find(value) == built.find(value), "native sidecar load should preserve ids");
    }

    {
        std::ofstream corrupt(native_sidecar, std::ios::binary | std::ios::trunc);
        corrupt << "corrupt";
    }
    const auto rebuilt = PthashBimap::load(path);
    for (const auto& value : values) {
        expect(rebuilt.find(value) == built.find(value), "corrupt native sidecar should rebuild");
    }

    std::filesystem::remove(path);
    std::filesystem::remove(native_sidecar);
}

void test_csv_loader_and_builder() {
    std::stringstream csv;
    csv << "Symbol,Company Name,Type\n";
    csv << "SPY,\"SPDR S&P 500 ETF Trust\",ETF\n";
    csv << "QQQ,Invesco QQQ Trust,ETF\n";
    csv << "IWM,iShares Russell 2000 ETF,ETF\n";

    const auto values = PthashBimap::load_values_from_csv(csv, "Company Name");
    expect(values.size() == 3, "CSV loader should read the selected column");
    expect(values[0] == "SPDR S&P 500 ETF Trust", "CSV loader should decode quoted fields");

    csv.clear();
    csv.seekg(0);
    const auto bimap = PthashBimap::from_csv(csv, "Symbol");
    expect(bimap.size() == 3, "CSV builder should build from selected column");
    expect(bimap.find("QQQ").has_value(), "CSV-built bimap should resolve values");
}

void test_json_array_loader_and_builder() {
    std::stringstream json;
    json << "[\"Bond\", \"Common Stock\", \"Depositary Receipt\", \"ETF\", \"Line\\nBreak\"]";

    const auto values = PthashBimap::load_values_from_json_array(json);
    expect(values.size() == 5, "JSON loader should read all strings");
    expect(values[4] == std::string("Line\nBreak"), "JSON loader should decode escapes");

    json.clear();
    json.seekg(0);
    const auto bimap = PthashBimap::from_json_array(json);
    expect(bimap.find("Common Stock").has_value(), "JSON-built bimap should resolve values");
    expect(bimap.find("missing") == std::nullopt, "JSON-built bimap should reject non-members");

    std::stringstream wrapped;
    wrapped << "{\"values\":[\"Bond\",\"ETF\",\"Common Stock\"]}";
    const auto wrapped_values = PthashBimap::load_values_from_json_array(wrapped);
    expect(wrapped_values.size() == 3, "wrapped OpenFIGI-style JSON should be accepted");
    expect(wrapped_values[1] == "ETF", "wrapped OpenFIGI-style JSON should preserve order");

    std::stringstream unicode;
    unicode << "[\"Smile: \\uD83D\\uDE00\"]";
    const auto unicode_values = PthashBimap::load_values_from_json_array(unicode);
    expect(unicode_values[0] == "Smile: \xF0\x9F\x98\x80",
           "JSON loader should decode surrogate pairs as UTF-8");

    bool threw = false;
    try {
        std::stringstream invalid("[\"\\uD83Dx\"]");
        (void)PthashBimap::load_values_from_json_array(invalid);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    expect(threw, "JSON loader should reject unpaired surrogates");
}

void test_invalid_persisted_width_is_rejected() {
    PthashBimap built(std::vector<std::string>{"Bond", "ETF"});
    std::stringstream buffer(std::ios::in | std::ios::out | std::ios::binary);
    built.save(buffer);
    auto bytes = buffer.str();
    bytes[13] = static_cast<char>(3);
    std::stringstream corrupt(bytes, std::ios::in | std::ios::binary);

    bool threw = false;
    try {
        (void)PthashBimap::load(corrupt);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    expect(threw, "invalid persisted id widths should be rejected");
}

void test_every_truncated_pthash_snapshot_is_rejected() {
    const std::vector<std::string> values = {"Bond", "Common Stock", "Depositary Receipt", "ETF"};
    PthashBimap bimap(values);
    std::ostringstream out(std::ios::binary);
    bimap.save(out);
    const auto bytes = out.str();

    for (std::size_t size = 0; size < bytes.size(); ++size) {
        expect(pthash_load_throws(bytes.substr(0, size)),
               "every truncated pthash snapshot should be rejected");
    }
}

void test_pthash_claimed_sizes_are_checked_before_allocation() {
    const auto huge_count_header =
        make_pthash_header(1, 0, std::numeric_limits<std::uint32_t>::max());
    expect(pthash_load_throws(huge_count_header),
           "pthash entry count should be bounded by the remaining payload");

    auto oversized_string_header = make_pthash_header(1, 0, 1);
    std::ostringstream entry(std::ios::binary);
    string_bimap::detail::write_pod(
        entry, static_cast<std::uint32_t>(std::numeric_limits<std::uint32_t>::max()));
    oversized_string_header += entry.str();
    expect(pthash_load_throws(oversized_string_header),
           "pthash string length should be bounded by the remaining payload");
}

// Damaged sidecars must be ignored, never handed to the PTHash loader.
void test_damaged_sidecar_is_ignored() {
    const auto path = (std::filesystem::temp_directory_path() / "pthash_damaged.bin").string();
    const auto sidecar = path + ".native.pthash";
    std::vector<std::string> values;
    for (int i = 0; i < 2000; ++i) {
        values.push_back("key" + std::to_string(i));
    }
    const PthashBimap bimap(values);
    bimap.save(path);

    std::ifstream in(sidecar, std::ios::binary);
    const std::string good((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::mt19937 rng(1);
    for (int iteration = 0; iteration < 300; ++iteration) {
        std::string damaged = good;
        for (int flip = 0; flip < 4; ++flip) {
            damaged[rng() % damaged.size()] ^= static_cast<char>(1U << (rng() % 8U));
        }
        if (iteration % 3 == 0) {
            damaged.resize(rng() % damaged.size());
        }
        std::ofstream(sidecar, std::ios::binary | std::ios::trunc) << damaged;
        const auto loaded = PthashBimap::load(path);
        expect(loaded.find("key7") == bimap.find("key7"), "damaged sidecar should be rebuilt");
    }
    std::filesystem::remove(path);
    std::filesystem::remove(sidecar);
}

#if defined(__unix__) || defined(__APPLE__)
void test_failed_save_is_reported_and_keeps_the_old_file() {
    const auto path = (std::filesystem::temp_directory_path() / "pthash_full.bin").string();
    PthashBimap(std::vector<std::string>{"old"}).save(path);

    // A file size limit makes the final flush fail, like a full disk.
    rlimit previous{};
    getrlimit(RLIMIT_FSIZE, &previous);
    const auto handler = std::signal(SIGXFSZ, SIG_IGN);
    rlimit limited = previous;
    limited.rlim_cur = 16;
    setrlimit(RLIMIT_FSIZE, &limited);
    bool threw = false;
    try {
        PthashBimap(std::vector<std::string>{"new", "values"}).save(path);
    } catch (const std::exception&) {
        threw = true;
    }
    setrlimit(RLIMIT_FSIZE, &previous);
    std::signal(SIGXFSZ, handler);

    expect(threw, "a failed save must be reported");
    expect(PthashBimap::load(path).contains("old"), "a failed save must keep the old file");
    std::filesystem::remove(path);
    std::filesystem::remove(path + ".native.pthash");
}
#endif

void test_by_id_rejects_out_of_range_wide_ids() {
    const PthashBimap bimap(std::vector<std::string>{"a", "b"});
    expect(bimap.by_id(std::uint64_t{1} << 32U).empty(), "wide IDs must not be truncated");
    expect(bimap.by_id(-1).empty(), "negative IDs have no string");
    expect(!bimap.by_id(std::size_t{1}).empty(), "in-range wide IDs should resolve");
}

void test_csv_multiline_fields_and_byte_order_marks() {
    std::istringstream csv("\xEF\xBB\xBFname,x\n\"two\n\nlines\",1\nplain,2\n");
    const auto values = PthashBimap::load_values_from_csv(csv, "name");
    expect(values == std::vector<std::string>{"two\n\nlines", "plain"},
           "quoted fields may span lines, after a byte order mark");
    std::istringstream json("\xEF\xBB\xBF[\"a\"]");
    expect(PthashBimap::load_values_from_json_array(json).size() == 1,
           "JSON may start with a byte order mark");
}

void test_csv_column_name_needs_a_header() {
    std::istringstream csv("SPY,ETF\nQQQ,ETF\n");
    bool rejected = false;
    try {
        (void)PthashBimap::load_values_from_csv(csv, "Symbol", 0, false);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    expect(rejected, "a column name without a header row should be rejected");

    const auto values = PthashBimap::load_values_from_csv(csv, std::nullopt, 0, false);
    expect(values.size() == 2, "a column index should work without a header row");
}

}  // namespace

int main() {
    expect(PthashBimap::available(), "pthash test target should only build when pthash is available");
    test_basic_lookup_and_reverse();
    test_deterministic_ids_ignore_input_order_and_duplicates();
    test_required_id_width_thresholds();
    test_find_as_and_round_trip_persistence();
    test_native_file_sidecar_round_trip();
    test_csv_loader_and_builder();
    test_json_array_loader_and_builder();
    test_invalid_persisted_width_is_rejected();
    test_every_truncated_pthash_snapshot_is_rejected();
    test_pthash_claimed_sizes_are_checked_before_allocation();
    test_damaged_sidecar_is_ignored();
#if defined(__unix__) || defined(__APPLE__)
    test_failed_save_is_reported_and_keeps_the_old_file();
#endif
    test_by_id_rejects_out_of_range_wide_ids();
    test_csv_multiline_fields_and_byte_order_marks();
    test_csv_column_name_needs_a_header();
    return 0;
}
