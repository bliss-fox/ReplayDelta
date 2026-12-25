#include <catch_amalgamated.hpp>

#include "replaydelta/core/process/external_process.hpp"
#include "replaydelta/core/trace/trace_record.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>

using namespace replaydelta::core;

namespace {

std::filesystem::path src_path(const std::string& rel) {
  return PathFromUtf8(REPLAYDELTA_SOURCE_DIR) / PathFromUtf8(rel);
}

std::filesystem::path make_temp_dir(const std::string& tag) {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = std::filesystem::temp_directory_path() /
                   PathFromUtf8("rd_cli_smoke_" + tag + "_" + std::to_string(stamp));
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  return dir;
}

ExternalProcessResult run_cli(const std::string& args_tail) {
  ExternalProcessSpec spec;
  spec.command_template = "\"" + std::string(REPLAYDELTA_CLI_PATH) + "\" " + args_tail;
  spec.timeout_ms = 30000;
  return RunExternalCommand(spec);
}

bool is_clean_ascii_text(const std::string& text) {
  return !text.empty() && std::all_of(text.begin(), text.end(), [](unsigned char c) {
    return c == '\n' || c == '\r' || c == '\t' || (c >= 0x20 && c <= 0x7E);
  });
}

std::string read_text_file(const std::filesystem::path& p) {
  std::ifstream ifs(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
}

} // namespace

TEST_CASE("CLI smoke covers --version, diff, run, reduce, orderbook, genesis, export-tracedesk", "[cli_smoke]") {
  const auto tmp = make_temp_dir("all");

  // 1. --version
  {
    const auto res = run_cli("--version");
    REQUIRE(res.launched);
    CHECK(res.exit_code == 0);
    CHECK(res.stdout_text.find("ReplayDelta 0.7.0") != std::string::npos);
  }

  // 2. diff on generic_jsonl_demo with rules -> RULE_VIOLATION (11) + HTML report
  {
    const auto out_dir = tmp / "diff_out";
    const auto res = run_cli(
        "diff \"" + PathToUtf8(src_path("cases/generic_jsonl_demo/baseline.jsonl")) + "\" \"" +
        PathToUtf8(src_path("cases/generic_jsonl_demo/candidate.jsonl")) + "\" --rules \"" +
        PathToUtf8(src_path("cases/generic_jsonl_demo/rules.json")) + "\" --out-dir \"" +
        PathToUtf8(out_dir) + "\" --html");
    REQUIRE(res.launched);
    CHECK(res.exit_code == 11);
    CHECK(std::filesystem::exists(out_dir / "report.json"));
    CHECK(std::filesystem::exists(out_dir / "report.html"));
  }

  // 3. run external commands via dummy_target (diverge -> exit 10)
  const auto run_input = tmp / "run_in.jsonl";
  {
    TraceStream s;
    std::string err;
    REQUIRE(LoadTraceFromString(
        "{\"seq\":1,\"entity\":\"A\",\"op\":\"create\",\"val\":1}\n"
        "{\"seq\":2,\"entity\":\"B\",\"op\":\"create\",\"val\":2}\n"
        "{\"seq\":3,\"entity\":\"B\",\"op\":\"exec\",\"val\":3}\n"
        "{\"seq\":4,\"entity\":\"A\",\"op\":\"noop\",\"val\":4}\n"
        "{\"_end\":true,\"count\":4}\n",
        "in", s, err));
    REQUIRE(WriteTraceToFile(run_input, s.records, true, err));

    const std::string dummy = std::string(REPLAYDELTA_DUMMY_PATH);
    const auto res = run_cli(
        "run --input \"" + PathToUtf8(run_input) + "\"" +
        " --baseline-cmd \"'" + dummy + "' --in {input} --mode match\"" +
        " --candidate-cmd \"'" + dummy + "' --in {input} --mode diverge\"");
    REQUIRE(res.launched);
    CHECK(res.exit_code == 10);
  }

  // 4. reduce writes runnable minimal.jsonl (4 -> 2 lines) and re-runs cleanly
  {
    const auto min_file = tmp / "minimal.jsonl";
    const std::string dummy = std::string(REPLAYDELTA_DUMMY_PATH);
    const auto res = run_cli(
        "reduce --input \"" + PathToUtf8(run_input) + "\"" +
        " --baseline-cmd \"'" + dummy + "' --in {input} --mode match\"" +
        " --candidate-cmd \"'" + dummy + "' --in {input} --mode diverge\"" +
        " --dep-key entity --out \"" + PathToUtf8(min_file) + "\"");
    REQUIRE(res.launched);
    CHECK(res.exit_code == 10);
    REQUIRE(std::filesystem::exists(min_file));

    TraceStream min_s;
    std::string err;
    REQUIRE(LoadTraceFromFile(min_file, min_s, err));
    CHECK(min_s.records.size() == 2);

    // Feed minimized file directly back to `replaydelta run` -> reproduces exit 10!
    const auto rerun = run_cli(
        "run --input \"" + PathToUtf8(min_file) + "\"" +
        " --baseline-cmd \"'" + dummy + "' --in {input} --mode match\"" +
        " --candidate-cmd \"'" + dummy + "' --in {input} --mode diverge\"");
    REQUIRE(rerun.launched);
    CHECK(rerun.exit_code == 10);
  }

  // 5. orderbook compare (match=0) and recover (match=0)
  {
    const auto cmp_out = tmp / "ob_compare";
    const auto cmp_res = run_cli(
        "orderbook compare --case \"" + PathToUtf8(src_path("cases/four_orders_repeat_trunc/case_2a.json")) +
        "\" --out-dir \"" + PathToUtf8(cmp_out) + "\"");
    REQUIRE(cmp_res.launched);
    CHECK(cmp_res.exit_code == 0);
    CHECK(is_clean_ascii_text(cmp_res.stdout_text));
    CHECK(is_clean_ascii_text(read_text_file(cmp_out / "report.json")));
    CHECK(is_clean_ascii_text(read_text_file(cmp_out / "report.html")));

    const auto rec_out = tmp / "ob_recover";
    const auto rec_res = run_cli("orderbook recover --out-dir \"" + PathToUtf8(rec_out) + "\"");
    REQUIRE(rec_res.launched);
    CHECK(rec_res.exit_code == 0);
    CHECK(std::filesystem::exists(rec_out / "report.json"));
    CHECK(std::filesystem::exists(rec_out / "report.html"));
    CHECK(is_clean_ascii_text(rec_res.stdout_text));
    CHECK(is_clean_ascii_text(read_text_file(rec_out / "report.json")));
    CHECK(is_clean_ascii_text(read_text_file(rec_out / "report.html")));
  }

  // 6. genesis + export-tracedesk standalone command
  {
    const auto gen_out = tmp / "gen_out";
    const auto td_out = tmp / "td_out";
    const auto gen_res = run_cli(
        "genesis --world \"" + PathToUtf8(src_path("cases/genesis_plate_pivot/genesis_world_run.json")) + "\"" +
        " --baseline-rev 1 --candidate-rev 2 --vary pivot_x_mm --out-dir \"" + PathToUtf8(gen_out) + "\"");
    REQUIRE(gen_res.launched);
    CHECK(gen_res.exit_code == 10);
    REQUIRE(std::filesystem::exists(gen_out / "report.json"));

    const auto exp_res = run_cli(
        "export-tracedesk --report \"" + PathToUtf8(gen_out / "report.json") +
        "\" --out-dir \"" + PathToUtf8(td_out) + "\"");
    REQUIRE(exp_res.launched);
    CHECK(exp_res.exit_code == 0);
    CHECK(std::filesystem::exists(td_out / "Genesis" / "runs.json"));
    CHECK(std::filesystem::exists(td_out / "ReplayDelta" / "report.html"));
  }

  // 7. Unknown command and CLI validation edge cases -> exit 2
  {
    const auto bad = run_cli("no-such-cmd");
    REQUIRE(bad.launched);
    CHECK(bad.exit_code == 2);

    const auto missing_input = run_cli("run --baseline-cmd \"echo {input}\" --candidate-cmd \"echo {input}\"");
    REQUIRE(missing_input.launched);
    CHECK(missing_input.exit_code == 2);
    CHECK(missing_input.stderr_text.find("--input") != std::string::npos);

    const auto missing_flag_val = run_cli("reduce --input");
    REQUIRE(missing_flag_val.launched);
    CHECK(missing_flag_val.exit_code == 2);
    CHECK(missing_flag_val.stderr_text.find("Missing value for --input") != std::string::npos);
  }

  // 8. OrderBook reduce on FileOrder vs LogTimeOrder counterexample -> exit 12 + runnable archive
  {
    const auto ob_red_dir = tmp / "ob_reord_reduce";
    const auto red_res = run_cli(
        "reduce --orderbook-case \"" + PathToUtf8(src_path("cases/four_orders_reordered/case.json")) +
        "\" --out-dir \"" + PathToUtf8(ob_red_dir) + "\"");
    REQUIRE(red_res.launched);
    CHECK(red_res.exit_code == 12);
    CHECK(std::filesystem::exists(ob_red_dir / "reduced_case.json"));
    CHECK(std::filesystem::exists(ob_red_dir / "reduced_input.mcap"));
    CHECK(is_clean_ascii_text(red_res.stdout_text));
    CHECK(is_clean_ascii_text(read_text_file(ob_red_dir / "report.json")));
    CHECK(is_clean_ascii_text(read_text_file(ob_red_dir / "report.html")));
  }

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}
