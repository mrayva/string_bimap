#include "common.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace {

using string_bimap_test::expect;

std::string tool_path;

std::string run_command(const std::string& command) {
    std::array<char, 256> buffer{};
    std::string output;
    FILE* pipe = popen(command.c_str(), "r");
    if (!pipe) {
        throw std::runtime_error("failed to open pipe");
    }
    while (fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) {
        output += buffer.data();
    }
    const int status = pclose(pipe);
    if (status != 0) {
        throw std::runtime_error("command failed: " + command);
    }
    return output;
}

void test_tool_build_dump_lookup() {
    const std::string json_path = "/tmp/pthash_tool_values.json";
    const std::string snapshot_path = "/tmp/pthash_tool_values.bin";
    const std::string sidecar_path = snapshot_path + ".native.pthash";

    {
        std::ofstream out(json_path);
        out << "{\"values\":[\"Bond\",\"Common Stock\",\"ETF\"]}\n";
    }

    std::filesystem::remove(snapshot_path);
    std::filesystem::remove(sidecar_path);

    const auto build_out =
        run_command(tool_path + " build --json-array-file " + json_path +
                    " --output " + snapshot_path);
    expect(build_out.find("size=3") != std::string::npos, "tool build should report cardinality");
    expect(std::filesystem::exists(snapshot_path), "tool build should write snapshot");
    expect(std::filesystem::exists(sidecar_path), "tool build should write native sidecar");

    const auto dump_out =
        run_command(tool_path + " dump --input " + snapshot_path);
    expect(dump_out.find("Bond") != std::string::npos, "tool dump should print values");
    expect(dump_out.find("Common Stock") != std::string::npos, "tool dump should print all rows");

    const auto lookup_out = run_command(tool_path + " lookup --input " +
                                        snapshot_path + " --value \"Common Stock\"");
    expect(lookup_out.find("found=true") != std::string::npos, "tool lookup should resolve members");
    expect(lookup_out.find("value=Common Stock") != std::string::npos,
           "tool lookup should print the matched value");

    std::filesystem::remove(json_path);
    std::filesystem::remove(snapshot_path);
    std::filesystem::remove(sidecar_path);
}

void test_tool_build_from_stdin() {
    const std::string snapshot_path = "/tmp/pthash_tool_stdin.bin";
    const std::string sidecar_path = snapshot_path + ".native.pthash";
    std::filesystem::remove(snapshot_path);
    std::filesystem::remove(sidecar_path);

    const auto build_out = run_command(
        std::string("printf '%s' '[\"Bond\",\"Common Stock\",\"ETF\"]' | ") +
        tool_path + " build --json-array-file - --output " + snapshot_path);
    expect(build_out.find("size=3") != std::string::npos, "stdin build should report cardinality");
    expect(std::filesystem::exists(snapshot_path), "stdin build should write snapshot");
    expect(std::filesystem::exists(sidecar_path), "stdin build should write native sidecar");

    std::filesystem::remove(snapshot_path);
    std::filesystem::remove(sidecar_path);
}

void test_tool_rejects_unknown_flags_and_accepts_any_order() {
    const std::string csv_path = "/tmp/pthash_tool_order.csv";
    const std::string snapshot_path = "/tmp/pthash_tool_order.bin";
    { std::ofstream(csv_path) << "other,name\nx,Bond\n"; }

    bool failed = false;
    try {
        // Bounded so that a regression to the old endless loop fails the test.
        (void)run_command("timeout 10 " + tool_path + " build --output " + snapshot_path +
                          " --bogus 2>/dev/null; test $? -eq 1 && exit 3");
    } catch (const std::runtime_error&) {
        failed = true;
    }
    expect(failed, "unknown flags should be rejected");

    (void)run_command(tool_path + " build --csv-file " + csv_path + " --output " +
                      snapshot_path + " --csv-column name");
    const auto dump = run_command(tool_path + " dump --input " + snapshot_path + " --values-only");
    expect(dump == "Bond\n", "input flags should apply on both sides of --output");

    std::filesystem::remove(csv_path);
    std::filesystem::remove(snapshot_path);
    std::filesystem::remove(snapshot_path + ".native.pthash");
}

void test_tool_rejects_bad_csv_arguments() {
    const std::string csv_path = "/tmp/pthash_tool_args.csv";
    const std::string snapshot_path = "/tmp/pthash_tool_args.bin";
    { std::ofstream(csv_path) << "name\nBond\n"; }
    std::filesystem::remove(snapshot_path);

    const std::string build =
        tool_path + " build --output " + snapshot_path + " --csv-file " + csv_path;
    for (const char* arguments : {" --csv-index abc", " --csv-index 1x", " --csv-index -1",
                                  " --csv-index ''", " --csv-column name --csv-no-header"}) {
        bool failed = false;
        try {
            (void)run_command(build + arguments + " 2>/dev/null");
        } catch (const std::runtime_error&) {
            failed = true;
        }
        expect(failed, "invalid CSV arguments should be rejected");
        expect(!std::filesystem::exists(snapshot_path), "a rejected build should write nothing");
    }
    std::filesystem::remove(csv_path);
}

}  // namespace

int main(int argc, char** argv) {
    expect(argc == 2, "pthash tool test requires the tool path");
    tool_path = argv[1];
    test_tool_build_dump_lookup();
    test_tool_build_from_stdin();
    test_tool_rejects_unknown_flags_and_accepts_any_order();
    test_tool_rejects_bad_csv_arguments();
    return 0;
}
