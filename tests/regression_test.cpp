#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "common.hpp"

namespace {

using namespace string_bimap_test;
using string_bimap::LoadOptions;
namespace fs = std::filesystem;

std::string scratch_path(const std::string& name, BackendProfile profile) {
    return (fs::temp_directory_path() /
            ("string_bimap_regression_" + name + "_" +
             std::to_string(static_cast<int>(profile))))
        .string();
}

// A compact index left over from before an erase must not bring the string back.
void test_stale_compact_index_does_not_resurrect(BackendProfile profile) {
    const auto path = scratch_path("stale", profile);
    remove_all_sidecars(path);
    StringBimap dict(0, profile);
    (void)dict.insert("a");
    (void)dict.insert("b");
    const auto c = dict.insert("c");
    dict.compact();
    expect(dict.erase(c), "erase should succeed");
    dict.save(path);
    fs::remove(path + ".native.state");

    auto loaded = StringBimap::load(path);
    expect(!loaded.find_id("c"), "erased string must stay erased");
    std::size_t matches = 0;
    loaded.for_each_with_prefix("c", [&](StringId, std::string_view) { ++matches; });
    expect(matches == 0, "erased string must not match a prefix");
    const auto again = loaded.insert("c");
    expect(again != c, "erased IDs must not be reused");
    expect(loaded.get_string(again) == "c", "reinserted string should be readable");
    expect(loaded.live_size() == 3, "reinsert should count as live");
    remove_all_sidecars(path);
}

// Keys beyond a mutable index's limit are either stored or rejected cleanly.
void test_long_keys_leave_a_consistent_dictionary(BackendProfile profile) {
    StringBimap dict(0, profile);
    const auto first = dict.insert("short");
    const std::string long_key(70000, 'x');
    bool stored = true;
    try {
        (void)dict.insert(long_key);
    } catch (const std::length_error&) {
        stored = false;
    }
    const std::size_t live = stored ? 2 : 1;
    expect(dict.live_size() == live && dict.size() == live, "counts should match the contents");
    expect(dict.contains(long_key) == stored, "lookup should agree with the insert result");
    const auto next = dict.insert("after");
    expect(next == first + live, "a rejected insert must not consume an ID");

    std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
    dict.save(stream);
    auto loaded = StringBimap::load(stream);
    expect(loaded.live_size() == dict.live_size(), "snapshot should stay loadable");
}

void test_insert_of_view_into_own_storage(BackendProfile profile) {
    StringBimap dict(0, profile);
    auto id = dict.insert(std::string(4096, 'a') + "tail");
    for (int i = 0; i < 64; ++i) {
        const std::string expected(dict.get_string(id).substr(1));
        id = dict.insert(dict.get_string(id).substr(1));
        expect(dict.get_string(id) == expected, "aliasing insert should copy the right bytes");
        expect(dict.find_id(expected) == id, "aliasing insert should index the right bytes");
    }
}

void test_delta_table_does_not_span_the_base_ids(BackendProfile profile) {
    const auto path = scratch_path("delta", profile);
    remove_all_sidecars(path);
    StringBimap dict(0, profile);
    for (int i = 0; i < 20000; ++i) {
        (void)dict.insert("k" + std::to_string(i));
    }
    dict.compact();
    const auto first = dict.insert("new-one");
    const auto second = dict.insert("new-two");
    expect(dict.erase(first), "erase of a delta string should succeed");
    expect(dict.memory_usage().delta.entry_table_bytes < 1024,
           "delta entry table should cover only delta IDs");

    dict.save(path);
    expect(fs::file_size(path + ".native.delta") < 1024, "delta sidecar should be small");
    auto loaded = StringBimap::load(path);
    expect(loaded.find_id("new-two") == second, "delta string should survive a native load");
    expect(!loaded.find_id("new-one"), "erased delta string should stay erased");
    expect(loaded.get_string(second) == "new-two", "reverse lookup should use the delta offset");
    expect(loaded.get_string(5) == "k5", "base strings should still resolve");
    std::vector<StringId> ids;
    loaded.for_each_with_prefix("new-", [&](StringId found, std::string_view) { ids.push_back(found); });
    expect(ids == std::vector<StringId>{second}, "prefix scan should report global IDs");
    const auto third = loaded.insert("new-three");
    expect(loaded.get_string(third) == "new-three", "insert after load should work");
    remove_all_sidecars(path);
}

void test_load_from_read_only_directory(BackendProfile profile) {
    const fs::path dir = scratch_path("readonly", profile);
    fs::create_directories(dir);
    fs::permissions(dir, fs::perms::owner_all);
    const auto path = (dir / "snapshot").string();
    remove_all_sidecars(path);
    {
        StringBimap dict(0, profile);
        (void)dict.insert("alpha");
        std::ofstream out(path, std::ios::binary);
        dict.save(out);
    }
    fs::permissions(dir, fs::perms::owner_read | fs::perms::owner_exec);
    bool loaded = false;
    try {
        loaded = StringBimap::load(path).contains("alpha");
    } catch (const std::exception& error) {
        std::cerr << "load threw: " << error.what() << '\n';
    }
    fs::permissions(dir, fs::perms::owner_all);
    fs::remove_all(dir);
    expect(loaded, "load must not require a writable directory");
}

// Damaged compact sidecars must be ignored, never handed to the trie libraries.
void test_damaged_compact_sidecars_are_ignored(BackendProfile profile) {
    const auto path = scratch_path("damaged", profile);
    remove_all_sidecars(path);
    StringBimap dict(0, profile);
    for (int i = 0; i < 2000; ++i) {
        (void)dict.insert("key" + std::to_string(i));
    }
    dict.compact();
    dict.save(path);
    const bool has_compact_index = dict.memory_usage().base.compact_index_bytes != 0;

    std::mt19937 rng(1);
    for (const char* suffix : {".compact.xcdat", ".compact.marisa", ".compact.ids"}) {
        const auto sidecar = path + suffix;
        if (!fs::exists(sidecar)) {
            continue;
        }
        std::string good;
        {
            std::ifstream in(sidecar, std::ios::binary);
            good.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        for (int iteration = 0; iteration < 200; ++iteration) {
            std::string damaged = good;
            for (int flip = 0; flip < 4; ++flip) {
                auto& byte = damaged[rng() % damaged.size()];
                byte = static_cast<char>(static_cast<unsigned char>(byte) ^ (1U << (rng() % 8U)));
            }
            if (iteration % 3 == 0) {
                damaged.resize(rng() % damaged.size());
            }
            std::ofstream(sidecar, std::ios::binary | std::ios::trunc) << damaged;
            // With and without the native snapshot, which take different paths.
            if (iteration % 2 == 0) {
                fs::remove(path + ".native.state");
            }
            auto loaded = StringBimap::load(path);
            expect(loaded.find_id("key7") == dict.find_id("key7"),
                   "damaged compact sidecar should be rebuilt");
            expect((loaded.memory_usage().base.compact_index_bytes != 0) == has_compact_index,
                   "rejecting a sidecar should not lose the compact index");
            dict.save(path);
        }
    }
    remove_all_sidecars(path);
}

void test_load_limits_id_space() {
    const auto path = scratch_path("limit", BackendProfile::FastLookup);
    remove_all_sidecars(path);
    StringBimap dict;
    for (const char* value : {"a", "b", "c"}) {
        (void)dict.insert(value);
    }
    dict.save(path);

    LoadOptions too_small;
    too_small.max_id_space = 2;
    bool threw = false;
    try {
        (void)StringBimap::load(path, too_small);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    expect(threw, "snapshot above the ID limit should be rejected");

    LoadOptions enough;
    enough.max_id_space = 3;
    expect(StringBimap::load(path, enough).live_size() == 3, "snapshot at the limit should load");
    remove_all_sidecars(path);
}

// A NUL byte in any key switches some compact indexes into a binary mode.
void test_absent_keys_with_nul_bytes(BackendProfile profile) {
    const std::string stored_nul("z\0w", 3);
    StringBimap dict(0, profile);
    (void)dict.insert("c");
    (void)dict.insert("ab");
    (void)dict.insert(stored_nul);
    dict.compact();

    for (const auto& absent : {std::string("c\0\0w", 4), std::string("c\0b", 3), std::string("c\0", 2),
                               std::string("ab\0w", 4)}) {
        expect(!dict.find_id(absent), "a string that was never inserted must not be found");
    }
    const auto added = dict.insert(std::string("c\0\0w", 4));
    expect(added == 3 && dict.live_size() == 4, "a new string should get a new ID");
    expect(dict.find_id(stored_nul) == StringId{2}, "a stored NUL string should still be found");
}

std::size_t count_matches(const StringBimap& dict, std::string_view prefix, bool unordered) {
    std::size_t matches = 0;
    const auto count = [&](StringId, std::string_view value) {
        expect(value.substr(0, prefix.size()) == prefix, "a match must start with the prefix");
        ++matches;
    };
    if (unordered) {
        dict.for_each_with_prefix_unordered(prefix, count);
    } else {
        dict.for_each_with_prefix(prefix, count);
    }
    return matches;
}

void test_prefix_longer_than_stored_key(BackendProfile profile) {
    StringBimap dict(0, profile);
    (void)dict.insert("abc");
    (void)dict.insert("xyz");
    dict.compact();
    for (const bool unordered : {false, true}) {
        expect(count_matches(dict, "ab", unordered) == 1, "a shorter prefix should match");
        expect(count_matches(dict, "abc", unordered) == 1, "a whole key should match itself");
        expect(count_matches(dict, "abcdef", unordered) == 0, "a longer prefix must not match");
        expect(count_matches(dict, "xyzzy", unordered) == 0, "a longer prefix must not match");
        expect(count_matches(dict, "abz", unordered) == 0, "a diverging prefix must not match");
    }
}

// Compares lookups and prefix matches on a compacted dictionary with a std::set.
void test_compacted_queries_match_a_reference(BackendProfile profile) {
    std::mt19937 rng(20261223);
    const std::string alphabet("ab\0\xff", 4);
    const auto word = [&](std::size_t max_length) {
        std::string out(1 + rng() % max_length, 'a');
        for (auto& ch : out) {
            ch = alphabet[rng() % alphabet.size()];
        }
        return out;
    };
    for (int round = 0; round < 50; ++round) {
        std::set<std::string> reference;
        StringBimap dict(0, profile);
        for (int i = 0; i < 40; ++i) {
            const auto key = word(8);
            reference.insert(key);
            (void)dict.insert(key);
        }
        dict.compact();
        for (int i = 0; i < 100; ++i) {
            const auto query = word(11);
            expect(dict.contains(query) == (reference.count(query) != 0),
                   "lookup should agree with the reference");
            std::size_t expected = 0;
            for (const auto& key : reference) {
                expected += key.compare(0, query.size(), query) == 0 ? 1 : 0;
            }
            expect(count_matches(dict, query, false) == expected,
                   "prefix matches should agree with the reference");
        }
    }
}

#if defined(STRING_BIMAP_HAS_XCDAT)
// StringBimap does not use common-prefix search, but the vendored headers ship it.
void test_vendored_xcdat_common_prefix_search() {
    const auto matches = [](const xcdat::trie_8_type& trie, std::string_view query) {
        std::vector<std::string> out;
        trie.prefix_search(query, [&](std::uint64_t, std::string_view key) { out.emplace_back(key); });
        return out;
    };
    const xcdat::trie_8_type two(std::vector<std::string>{"abc", "xyz"});
    expect(matches(two, "ab").empty(), "a query shorter than the key must not match it");
    expect(matches(two, "abd").empty(), "a diverging query must not match");
    expect(matches(two, "abcd") == std::vector<std::string>{"abc"}, "a stored prefix should match");

    const xcdat::trie_8_type one(std::vector<std::string>{"a"});
    expect(matches(one, "c").empty(), "a single-key trie must compare before matching");
    expect(matches(one, "ab") == std::vector<std::string>{"a"}, "a single stored prefix should match");
}
#endif

}  // namespace

int main() {
    for_each_profile([](BackendProfile profile) {
        test_stale_compact_index_does_not_resurrect(profile);
        test_long_keys_leave_a_consistent_dictionary(profile);
        test_insert_of_view_into_own_storage(profile);
        test_delta_table_does_not_span_the_base_ids(profile);
        test_load_from_read_only_directory(profile);
        test_damaged_compact_sidecars_are_ignored(profile);
        test_absent_keys_with_nul_bytes(profile);
        test_prefix_longer_than_stored_key(profile);
        test_compacted_queries_match_a_reference(profile);
    });
    test_load_limits_id_space();
#if defined(STRING_BIMAP_HAS_XCDAT)
    test_vendored_xcdat_common_prefix_search();
#endif
}
