#include <catch_amalgamated.hpp>

#include "replaydelta/core/process/external_process.hpp"
#include "replaydelta/core/trace/trace_record.hpp"
#include "replaydelta/core/util/sha256.hpp"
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

TEST_CASE("MATCH reports distinguish tolerance from ignored fields", "[cli_smoke]") {
  const auto demo = src_path("cases/generic_jsonl_demo");
  const auto cmd = "diff \"" + PathToUtf8(demo / "baseline.jsonl") + "\" \"" +
                   PathToUtf8(demo / "candidate.jsonl") + "\" --json ";
  const auto tolerated = run_cli(cmd + "--tol 2");
  const auto ignored = run_cli(cmd + "--ignore temp_c,ke_j");
  REQUIRE(tolerated.exit_code == 0);
  REQUIRE(ignored.exit_code == 0);
  const auto a = nlohmann::json::parse(tolerated.stdout_text);
  const auto b = nlohmann::json::parse(ignored.stdout_text);
  REQUIRE(a.at("verdict") == "MATCH");
  REQUIRE(b.at("verdict") == "MATCH");
  const auto& tol_policy = a.at("metadata").at("comparison_policy");
  const auto& ignore_policy = b.at("metadata").at("comparison_policy");
  CHECK(tol_policy.at("key").is_null());
  CHECK(tol_policy.at("input_mode") == "auto");
  CHECK(tol_policy.at("input_fields") == nlohmann::json::array({"input"}));
  CHECK(tol_policy.at("abs_tol") == "2");
  CHECK(tol_policy.at("rel_tol").is_null());
  CHECK(tol_policy.at("ignore_fields") == nlohmann::json::array());
  CHECK(tol_policy.at("rules_sha256").is_null());
  CHECK(tol_policy.at("rule_count") == 0);
  CHECK(ignore_policy.at("abs_tol").is_null());
  CHECK(ignore_policy.at("ignore_fields") == nlohmann::json::array({"temp_c", "ke_j"}));
}

TEST_CASE("CLI preflights all output paths before executing either command", "[cli_smoke]") {
  const auto tmp = make_temp_dir("collisions");
  const std::string trace = "{\"val\":3,\"trigger\":true}\n{\"_end\":true,\"count\":1}\n";
  const auto input = tmp / "candidate_output.jsonl";
  std::ofstream(input, std::ios::binary) << trace;
  const std::string rules = R"([{"kind":"non_negative","field":"val"}])";
  std::ofstream(tmp / "rules.json", std::ios::binary) << rules;

  const std::string dummy = std::string(REPLAYDELTA_DUMMY_PATH);
  const std::string commands =
      " --baseline-cmd \"'" + dummy + "' --in {input} --out {output} --mode match\""
      " --candidate-cmd \"'" + dummy + "' --in {input} --out {output} --mode diverge\"";
  auto invoke = [&](const std::string& args) {
    ExternalProcessSpec spec;
    spec.working_dir = tmp;
    spec.command_template = "\"" + std::string(REPLAYDELTA_CLI_PATH) + "\" " + args;
    spec.timeout_ms = 30000;
    return RunExternalCommand(spec);
  };
  auto reject = [&](const std::string& args) {
    INFO(args);
    const auto res = invoke(args);
    REQUIRE(res.launched);
    CHECK(res.exit_code == 2);
    CHECK(res.stderr_text.find("conflicts with") != std::string::npos);
    CHECK(read_text_file(input) == trace);
    CHECK(read_text_file(tmp / "rules.json") == rules);
    CHECK_FALSE(std::filesystem::exists(tmp / "report.json"));
  };

  // A candidate-only conflict must prevent even the baseline child from writing.
  reject("run --input ./candidate_output.jsonl --out-dir ." + commands);
  CHECK_FALSE(std::filesystem::exists(tmp / "baseline_output.jsonl"));

  // A directory in a generated file slot must survive even if it is empty.
  std::filesystem::create_directories(tmp / "reserved" / "candidate_output.jsonl");
  reject("run --input candidate_output.jsonl --out-dir reserved" + commands);
  CHECK(std::filesystem::is_directory(tmp / "reserved" / "candidate_output.jsonl"));
  CHECK_FALSE(std::filesystem::exists(tmp / "reserved" / "baseline_output.jsonl"));

  // Detect file/directory conflicts in either order before any outputs exist.
  reject("run --input candidate_output.jsonl --out-dir nested"
         " --html-out nested/baseline_output.jsonl/child.htm" + commands);
  CHECK_FALSE(std::filesystem::exists(tmp / "nested"));
  reject("reduce --input candidate_output.jsonl --out minimal --out-dir minimal/reports" + commands);
  CHECK_FALSE(std::filesystem::exists(tmp / "minimal"));
  reject("diff candidate_output.jsonl candidate_output.jsonl --out-dir . --html-out candidate_output.jsonl/child.htm");
  reject("diff candidate_output.jsonl candidate_output.jsonl --out-dir . --html-out report.json/child.htm");
  reject("diff candidate_output.jsonl candidate_output.jsonl --out-dir . --html-out bundle --export-tracedesk bundle");
  CHECK_FALSE(std::filesystem::exists(tmp / "bundle"));

  std::filesystem::create_hard_link(input, tmp / "linked.jsonl");
  reject("run --input linked.jsonl --out-dir ." + commands);
  CHECK_FALSE(std::filesystem::exists(tmp / "baseline_output.jsonl"));
  CHECK(std::filesystem::equivalent(input, tmp / "linked.jsonl"));
  reject("reduce --input candidate_output.jsonl --out linked.jsonl" + commands);
  reject("reduce --input candidate_output.jsonl --rules rules.json --out rules.json" + commands);
  reject("reduce --input candidate_output.jsonl --out ./report.json --out-dir ." + commands);
#ifdef _WIN32
  reject("reduce --input candidate_output.jsonl --out REPORT.JSON --out-dir ." + commands);
#else
  std::filesystem::create_symlink("candidate_output.jsonl", tmp / "alias.jsonl");
  reject("reduce --input candidate_output.jsonl --out alias.jsonl" + commands);
  std::filesystem::create_symlink("report.json", tmp / "dangling.jsonl");
  const auto dangling = invoke("reduce --input candidate_output.jsonl --out dangling.jsonl --out-dir ." + commands);
  CHECK(dangling.exit_code == 2);
  CHECK(dangling.stderr_text.find("dangling symbolic link") != std::string::npos);
  CHECK_FALSE(std::filesystem::exists(tmp / "report.json"));
#endif
#if REPLAYDELTA_HAS_RECOVERY
  reject("orderbook recover --out-dir . --html-out hundred_before.db");
  const auto journal = tmp / "hundred_before.db-journal";
  std::ofstream(journal, std::ios::binary) << trace;
  reject("orderbook recover --out-dir . --case hundred_before.db-journal");
  CHECK(read_text_file(journal) == trace);
  CHECK_FALSE(std::filesystem::exists(tmp / "hundred_before.db"));
#endif
  reject("diff candidate_output.jsonl linked.jsonl --rules rules.json --out-dir . --html-out rules.json");
  reject("genesis --world candidate_output.jsonl --html-out linked.jsonl");
  std::filesystem::create_directory(tmp / "ReplayDelta");
  std::filesystem::create_hard_link(input, tmp / "ReplayDelta" / "report.json");
  reject("export-tracedesk --report candidate_output.jsonl --out-dir .");
  reject("diff candidate_output.jsonl linked.jsonl --export-tracedesk .");
  CHECK_FALSE(std::filesystem::exists(tmp / "Genesis"));

  const auto scratch = invoke("run --input candidate_output.jsonl" + commands);
  REQUIRE(scratch.launched);
  CHECK(scratch.exit_code == 10);
  CHECK_FALSE(std::filesystem::exists(tmp / "baseline_output.jsonl"));
  CHECK(read_text_file(input) == trace);

  // With stdout-only commands, the similarly named input is a valid source.
  const auto ok = invoke("run --input candidate_output.jsonl --out-dir ."
                         " --baseline-cmd \"'" + dummy + "' --in {input}\""
                         " --candidate-cmd \"'" + dummy + "' --in {input}\"");
  REQUIRE(ok.launched);
  CHECK(ok.exit_code == 0);
  CHECK(std::filesystem::exists(tmp / "report.json"));
  CHECK(read_text_file(input) == trace);
  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}

#if REPLAYDELTA_HAS_ORDERBOOK
TEST_CASE("OrderBook reports and reductions protect the source MCAP", "[cli_smoke]") {
  const auto tmp = make_temp_dir("archive_collision");
  const auto source = src_path("cases/four_orders_reordered");
  const auto manifest = tmp / "case.json";
  const auto archive = tmp / "orders_reordered.mcap";
  std::filesystem::copy_file(source / manifest.filename(), manifest);
  std::filesystem::copy_file(source / archive.filename(), archive);
  const auto original = read_text_file(archive);
  REQUIRE_FALSE(original.empty());

  const auto compare = run_cli("orderbook compare --case \"" + PathToUtf8(manifest) +
                               "\" --out-dir \"" + PathToUtf8(tmp) +
                               "\" --html-out \"" + PathToUtf8(archive) + "\"");
  REQUIRE(compare.launched);
  CHECK(compare.exit_code == 2);
  CHECK(compare.stderr_text.find("conflicts with") != std::string::npos);
  REQUIRE(read_text_file(archive) == original);
  CHECK_FALSE(std::filesystem::exists(tmp / "report.json"));

  std::filesystem::create_hard_link(archive, tmp / "reduced_input.mcap");
  const auto reduce = run_cli("reduce --orderbook-case \"" + PathToUtf8(manifest) +
                              "\" --out-dir \"" + PathToUtf8(tmp) + "\"");
  REQUIRE(reduce.launched);
  CHECK(reduce.exit_code == 2);
  CHECK(reduce.stderr_text.find("conflicts with") != std::string::npos);
  CHECK(read_text_file(archive) == original);
  CHECK_FALSE(std::filesystem::exists(tmp / "reduced_case.json"));
  CHECK_FALSE(std::filesystem::exists(tmp / "report.json"));
  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}
#endif

TEST_CASE("CLI smoke covers --version, diff, run, reduce, orderbook, genesis, export-tracedesk", "[cli_smoke]") {
  const auto tmp = make_temp_dir("all");

  // 1. --version
  {
    const auto res = run_cli("--version");
    REQUIRE(res.launched);
    CHECK(res.exit_code == 0);
    CHECK(res.stdout_text.find("ReplayDelta " REPLAYDELTA_VERSION) != std::string::npos);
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
    CHECK(is_clean_ascii_text(res.stdout_text));
    CHECK(std::filesystem::exists(out_dir / "report.json"));
    CHECK(std::filesystem::exists(out_dir / "report.html"));
    const auto report = nlohmann::json::parse(read_text_file(out_dir / "report.json"));
    const auto& policy = report.at("metadata").at("comparison_policy");
    const auto rules_bytes = read_text_file(src_path("cases/generic_jsonl_demo/rules.json"));
    CHECK(policy.at("rules_sha256") == sha256_hex(rules_bytes));
    CHECK(policy.at("rule_count") == 5);
  }

  // 3. run external commands via dummy_target (diverge -> exit 10)
  const auto run_input = tmp / "run_in.jsonl";
  const auto run_rules = tmp / "run_rules.json";
  const std::string rule_bytes = "[{\"id\":\"positive\",\"kind\":\"non_negative\",\"field\":\"val\"}]\r\n";
  std::ofstream(run_rules, std::ios::binary) << rule_bytes;
  const auto policy_flags = " --json --rules \"" + PathToUtf8(run_rules) + "\" --input-fields val --key seq";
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
        " --candidate-cmd \"'" + dummy + "' --in {input} --mode diverge\"" + policy_flags);
    REQUIRE(res.launched);
    CHECK(res.exit_code == 10);
    const auto report = nlohmann::json::parse(res.stdout_text);
    const auto& policy = report.at("metadata").at("comparison_policy");
    CHECK(policy.at("key") == "seq");
    CHECK(policy.at("input_mode") == "explicit");
    CHECK(policy.at("input_fields") == nlohmann::json::array({"val"}));
    CHECK(policy.at("rules_sha256") == sha256_hex(rule_bytes));
    CHECK(policy.at("rule_count") == 1);
  }

  // 4. reduce writes runnable minimal.jsonl (4 -> 2 lines) and re-runs cleanly
  {
    const auto min_file = tmp / "minimal.jsonl";
    const std::string dummy = std::string(REPLAYDELTA_DUMMY_PATH);
    const auto res = run_cli(
        "reduce --input \"" + PathToUtf8(run_input) + "\"" +
        " --baseline-cmd \"'" + dummy + "' --in {input} --mode match\"" +
        " --candidate-cmd \"'" + dummy + "' --in {input} --mode diverge\"" +
        " --dep-key entity --out \"" + PathToUtf8(min_file) + "\"" + policy_flags);
    REQUIRE(res.launched);
    CHECK(res.exit_code == 10);
    REQUIRE(std::filesystem::exists(min_file));
    const auto report = nlohmann::json::parse(res.stdout_text);
    const auto& policy = report.at("metadata").at("comparison_policy");
    CHECK(policy.at("key") == "seq");
    CHECK(policy.at("rules_sha256") == sha256_hex(rule_bytes));
    CHECK(policy.at("rule_count") == 1);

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

  // 5. orderbook compare (match=0) and recover (match=0), or clean disabled error (exit 2)
  {
#if REPLAYDELTA_HAS_ORDERBOOK
    const auto cmp_out = tmp / "ob_compare";
    const auto cmp_res = run_cli(
        "orderbook compare --case \"" + PathToUtf8(src_path("cases/four_orders_repeat_trunc/case_2a.json")) +
        "\" --out-dir \"" + PathToUtf8(cmp_out) + "\"");
    REQUIRE(cmp_res.launched);
    CHECK(cmp_res.exit_code == 0);
    CHECK(is_clean_ascii_text(cmp_res.stdout_text));
    CHECK(is_clean_ascii_text(read_text_file(cmp_out / "report.json")));
    CHECK(is_clean_ascii_text(read_text_file(cmp_out / "report.html")));
#else
    const auto cmp_res = run_cli(
        "orderbook compare --case \"" + PathToUtf8(src_path("cases/four_orders_repeat_trunc/case_2a.json")) + "\"");
    REQUIRE(cmp_res.launched);
    CHECK(cmp_res.exit_code == 2);
    CHECK(cmp_res.stderr_text.find("OrderBook support disabled") != std::string::npos);
#endif

#if REPLAYDELTA_HAS_RECOVERY
    const auto rec_out = tmp / "ob_recover";
    const auto rec_res = run_cli("orderbook recover --out-dir \"" + PathToUtf8(rec_out) + "\"");
    REQUIRE(rec_res.launched);
    CHECK(rec_res.exit_code == 0);
    CHECK(std::filesystem::exists(rec_out / "report.json"));
    CHECK(std::filesystem::exists(rec_out / "report.html"));
    CHECK(is_clean_ascii_text(rec_res.stdout_text));
    CHECK(is_clean_ascii_text(read_text_file(rec_out / "report.json")));
    CHECK(is_clean_ascii_text(read_text_file(rec_out / "report.html")));
#else
    const auto rec_res = run_cli("orderbook recover --out-dir \"" + PathToUtf8(tmp / "ob_recover_dis") + "\"");
    REQUIRE(rec_res.launched);
    CHECK(rec_res.exit_code == 2);
    CHECK(rec_res.stderr_text.find("disabled in this build") != std::string::npos);
#endif
  }

  // 6. genesis + export-tracedesk standalone command
  {
    const auto gen_out = tmp / "gen_out";
    const auto td_out = tmp / "td_out";
    const auto gen_rules = tmp / "gen_rules.json";
    const std::string gen_rule_bytes = R"([{"id":"time","kind":"non_negative","field":"time_us"}])";
    std::ofstream(gen_rules, std::ios::binary) << gen_rule_bytes;
    const auto gen_res = run_cli(
        "genesis --world \"" + PathToUtf8(src_path("cases/genesis_plate_pivot/genesis_world_run.json")) + "\"" +
        " --baseline-rev 1 --candidate-rev 2 --vary pivot_x_mm --out-dir \"" + PathToUtf8(gen_out) +
        "\" --rules \"" + PathToUtf8(gen_rules) + "\"");
    REQUIRE(gen_res.launched);
    CHECK(gen_res.exit_code == 10);
    REQUIRE(std::filesystem::exists(gen_out / "report.json"));
    const auto gen = nlohmann::json::parse(read_text_file(gen_out / "report.json"));
    const auto& policy = gen.at("metadata").at("comparison_policy");
    CHECK(policy.at("key") == "time_us");
    CHECK(policy.at("rules_sha256") == sha256_hex(gen_rule_bytes));
    CHECK(policy.at("rule_count") == 1);

    const auto exp_res = run_cli(
        "export-tracedesk --report \"" + PathToUtf8(gen_out / "report.json") +
        "\" --out-dir \"" + PathToUtf8(td_out) + "\"");
    REQUIRE(exp_res.launched);
    CHECK(exp_res.exit_code == 0);
    CHECK(std::filesystem::exists(td_out / "Genesis" / "runs.json"));
    CHECK(std::filesystem::exists(td_out / "ReplayDelta" / "report.html"));
    const auto exported = nlohmann::json::parse(read_text_file(td_out / "ReplayDelta" / "report.json"));
    CHECK(exported.at("metadata").at("comparison_policy") == policy);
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

  // 8. OrderBook reduce on FileOrder vs LogTimeOrder counterexample -> exit 12 + runnable archive (or disabled exit 2)
  {
    const auto ob_red_dir = tmp / "ob_reord_reduce";
    const auto red_res = run_cli(
        "reduce --orderbook-case \"" + PathToUtf8(src_path("cases/four_orders_reordered/case.json")) +
        "\" --out-dir \"" + PathToUtf8(ob_red_dir) + "\"");
    REQUIRE(red_res.launched);
#if REPLAYDELTA_HAS_ORDERBOOK
    CHECK(red_res.exit_code == 12);
    CHECK(std::filesystem::exists(ob_red_dir / "reduced_case.json"));
    CHECK(std::filesystem::exists(ob_red_dir / "reduced_input.mcap"));
    CHECK(is_clean_ascii_text(red_res.stdout_text));
    CHECK(is_clean_ascii_text(read_text_file(ob_red_dir / "report.json")));
    CHECK(is_clean_ascii_text(read_text_file(ob_red_dir / "report.html")));
#else
    CHECK(red_res.exit_code == 2);
    CHECK(red_res.stderr_text.find("OrderBook support disabled") != std::string::npos);
#endif
  }

  // 9. Stage 2A P1 CLI fixes: --html validation, run --cwd with relative --out-dir,
  //    reduce {input} validation, JSON array preservation, --cwd, signature pinning, stderr, and --orderbook-case flag rejection.
  {
    const std::string dummy = std::string(REPLAYDELTA_DUMMY_PATH);

    // 9a. Standalone --html without --out-dir or --html-out -> exit 2
    {
      const auto html_err = run_cli(
          "diff \"" + PathToUtf8(src_path("cases/generic_jsonl_demo/baseline.jsonl")) + "\" \"" +
          PathToUtf8(src_path("cases/generic_jsonl_demo/candidate.jsonl")) + "\" --html");
      REQUIRE(html_err.launched);
      CHECK(html_err.exit_code == 2);
      CHECK(html_err.stderr_text.find("--html requires --out-dir <dir> or --html-out <file.html>") != std::string::npos);
    }

    // 9b. `run --cwd <subdir> --out-dir <relative_dir>` with {input} and {output} works seamlessly!
    {
      const auto parent_dir = tmp / "cwd_test_parent";
      const auto child_cwd = parent_dir / "child_cwd";
      std::error_code ec;
      std::filesystem::create_directories(child_cwd, ec);
      REQUIRE_FALSE(ec);

      const auto rel_in = parent_dir / "rel_in.jsonl";
      {
        std::ofstream ofs(rel_in, std::ios::binary | std::ios::trunc);
        ofs << "{\"id\":1,\"val\":4,\"trigger\":true}\n{\"_end\":true,\"count\":1}\n";
      }

      ExternalProcessSpec cli_spec;
      cli_spec.working_dir = parent_dir;
      cli_spec.command_template =
          "\"" + std::string(REPLAYDELTA_CLI_PATH) +
          "\" run --cwd child_cwd --input rel_in.jsonl --out-dir rel_out"
          " --baseline-cmd \"'" + dummy + "' --in {input} --out {output} --mode match\""
          " --candidate-cmd \"'" + dummy + "' --in {input} --out {output} --mode diverge\"";
      const auto res = RunExternalCommand(cli_spec);
      REQUIRE(res.launched);
      CHECK(res.exit_code == 10);
      CHECK(std::filesystem::exists(parent_dir / "rel_out" / "report.json"));
      CHECK(std::filesystem::exists(parent_dir / "rel_out" / "baseline_output.jsonl"));
      CHECK(std::filesystem::exists(parent_dir / "rel_out" / "candidate_output.jsonl"));
    }

    // 9c. `reduce` without {input} in either command fails with exit 2 (no fake minimization!)
    {
      const auto no_in_res = run_cli(
          "reduce --input \"" + PathToUtf8(run_input) + "\"" +
          " --baseline-cmd \"'" + dummy + "' --mode match\"" +
          " --candidate-cmd \"'" + dummy + "' --mode diverge\"" +
          " --out \"" + PathToUtf8(tmp / "fake_min.jsonl") + "\"");
      REQUIRE(no_in_res.launched);
      CHECK(no_in_res.exit_code == 2);
      CHECK(no_in_res.stderr_text.find("{input}") != std::string::npos);
    }

    // 9d. `reduce` preserves JSON array format when --input is a JSON array [...] and supports --cwd
    {
      const auto arr_parent = tmp / "arr_reduce";
      const auto arr_cwd = arr_parent / "sub_cwd";
      std::error_code ec;
      std::filesystem::create_directories(arr_cwd, ec);
      REQUIRE_FALSE(ec);

      const auto arr_in = arr_parent / "in_array.json";
      {
        std::ofstream ofs(arr_in, std::ios::binary | std::ios::trunc);
        ofs << R"([
          {"seq":1,"entity":"A","op":"create","val":1},
          {"seq":2,"entity":"B","op":"create","val":2},
          {"seq":3,"entity":"B","op":"exec","val":3},
          {"seq":4,"entity":"A","op":"noop","val":4},
          {"_end":true,"count":4}
        ])";
      }

      ExternalProcessSpec red_spec;
      red_spec.working_dir = arr_parent;
      red_spec.command_template =
          "\"" + std::string(REPLAYDELTA_CLI_PATH) +
          "\" reduce --cwd sub_cwd --input in_array.json"
          " --baseline-cmd \"'" + dummy + "' --in {input} --out {output} --mode match\""
          " --candidate-cmd \"'" + dummy + "' --in {input} --out {output} --mode diverge\""
          " --dep-key entity --out min_array.json";
      const auto res = RunExternalCommand(red_spec);
      REQUIRE(res.launched);
      CHECK(res.exit_code == 10);
      const auto out_arr = arr_parent / "min_array.json";
      REQUIRE(std::filesystem::exists(out_arr));

      const std::string out_text = read_text_file(out_arr);
      REQUIRE_FALSE(out_text.empty());
      CHECK(out_text.front() == '[');
      TraceStream reloaded;
      std::string err;
      REQUIRE(LoadTraceFromFile(out_arr, reloaded, err));
      CHECK(reloaded.was_json_array);
      CHECK(reloaded.records.size() == 2);
    }

    // 9e. `reduce` pins failure signature (DIFF field_path) so ddmin cannot slip to an unrelated field diff
    {
      const auto pin_in = tmp / "pin_in.jsonl";
      const auto pin_out = tmp / "pin_min.jsonl";
      {
        std::ofstream ofs(pin_in, std::ios::binary | std::ios::trunc);
        // Full trace first diverges on "result" (record 2: B create + B exec), while record 3 has alt_trigger ("alt_result").
        // Without signature pinning, ddmin would drop records 1-2 and shrink to only record 3 (1 record, diverging on "alt_result")!
        ofs << "{\"seq\":1,\"entity\":\"B\",\"op\":\"create\",\"val\":1,\"alt_val\":1}\n"
            << "{\"seq\":2,\"entity\":\"B\",\"op\":\"exec\",\"val\":2,\"alt_val\":1}\n"
            << "{\"seq\":3,\"entity\":\"C\",\"op\":\"noop\",\"val\":3,\"alt_val\":1,\"alt_trigger\":true}\n"
            << "{\"_end\":true,\"count\":3}\n";
      }
      const auto pin_res = run_cli(
          "reduce --input \"" + PathToUtf8(pin_in) + "\"" +
          " --baseline-cmd \"'" + dummy + "' --in {input} --mode match-pin\"" +
          " --candidate-cmd \"'" + dummy + "' --in {input} --mode diverge-pin\"" +
          " --dep-key entity --out \"" + PathToUtf8(pin_out) + "\" --json");
      REQUIRE(pin_res.launched);
      CHECK(pin_res.exit_code == 10);
      const auto j = nlohmann::json::parse(pin_res.stdout_text, nullptr, false);
      REQUIRE_FALSE(j.is_discarded());
      REQUIRE(j["first_output_diff"].is_object());
      CHECK(j["first_output_diff"]["field_path"] == "result");
      TraceStream min_pin;
      std::string err;
      REQUIRE(LoadTraceFromFile(pin_out, min_pin, err));
      REQUIRE(min_pin.records.size() == 2);
      CHECK(min_pin.records[0].data["entity"] == "B");
      CHECK(min_pin.records[1].data["entity"] == "B");

      // Also verify RULE_VIOLATION signature pinning (matches violations.front().rule_id).
      const auto rpin_in = tmp / "rpin_in.jsonl";
      const auto rpin_rules = tmp / "rpin_rules.json";
      const auto rpin_out = tmp / "rpin_min.jsonl";
      {
        std::ofstream ofs(rpin_in, std::ios::binary | std::ios::trunc);
        // Rule 1 ("nn_res"): result >= 0 violated on record 1-2 (entity B create+exec in diverge? No: violate mode sets val=-10 on trigger=true!).
        // Record 1: val=5, tag=100 (violates bnd_tag if rule evaluated first, wait: rules are evaluated in order!).
        // Rule 1 ("nn_res"): non_negative on "result". Violated ONLY when trigger=true (record 2, val=-10 -> result=-20).
        // Rule 2 ("bnd_val"): bounds on "alt_val" <= 5. Violated on record 1 (alt_val=99).
        // Full trace violations[0].rule_id == "nn_res" (rule 1 evaluated first across all records).
        // Dropping record 2 still yields RULE_VIOLATION via "bnd_val", so without pinning ddmin could shrink to record 1!
        ofs << "{\"seq\":1,\"val\":1,\"alt_val\":99}\n"
            << "{\"seq\":2,\"val\":2,\"alt_val\":1,\"trigger\":true}\n"
            << "{\"seq\":3,\"val\":3,\"alt_val\":1}\n"
            << "{\"_end\":true,\"count\":3}\n";
      }
      {
        std::ofstream ofs(rpin_rules, std::ios::binary | std::ios::trunc);
        ofs << R"([
          {"id":"nn_res","kind":"non_negative","field":"result"},
          {"id":"bnd_alt","kind":"bounds","field":"alt_val","max":5}
        ])";
      }
      const auto rpin_res = run_cli(
          "reduce --input \"" + PathToUtf8(rpin_in) + "\"" +
          " --baseline-cmd \"'" + dummy + "' --in {input} --mode violate\"" +
          " --candidate-cmd \"'" + dummy + "' --in {input} --mode violate\"" +
          " --rules \"" + PathToUtf8(rpin_rules) + "\" --out \"" + PathToUtf8(rpin_out) + "\" --json");
      REQUIRE(rpin_res.launched);
      CHECK(rpin_res.exit_code == 11);
      const auto rj = nlohmann::json::parse(rpin_res.stdout_text, nullptr, false);
      REQUIRE_FALSE(rj.is_discarded());
      REQUIRE(rj["violations"].is_array());
      REQUIRE_FALSE(rj["violations"].empty());
      CHECK(rj["violations"][0]["rule_id"] == "nn_res");
      TraceStream rmin;
      REQUIRE(LoadTraceFromFile(rpin_out, rmin, err));
      REQUIRE(rmin.records.size() == 1);
      CHECK(rmin.records[0].data["seq"] == 2);
    }

    // 9f. `reduce` surfaces child stderr on non-zero exit
    {
      const auto fail_res = run_cli(
          "reduce --input \"" + PathToUtf8(run_input) + "\"" +
          " --baseline-cmd \"'" + dummy + "' --in {input} --mode fail\"" +
          " --candidate-cmd \"'" + dummy + "' --in {input} --mode match\"" +
          " --out \"" + PathToUtf8(tmp / "fail_min.jsonl") + "\"");
      REQUIRE(fail_res.launched);
      CHECK(fail_res.exit_code == 2);
      CHECK(fail_res.stderr_text.find("dummy_target simulated failure") != std::string::npos);
    }

    // 9g. `reduce --orderbook-case` rejects unsupported flags cleanly with exit 2
    {
      const auto bad_ob = run_cli(
          "reduce --orderbook-case \"" + PathToUtf8(src_path("cases/four_orders_reordered/case.json")) +
          "\" --out-dir \"" + PathToUtf8(tmp / "ob_bad") +
          "\" --tol 0.1 --dep-key order_id --rules r.json --cwd .");
      REQUIRE(bad_ob.launched);
      CHECK(bad_ob.exit_code == 2);
#if REPLAYDELTA_HAS_ORDERBOOK
      CHECK(bad_ob.stderr_text.find("not supported with --orderbook-case") != std::string::npos);
#else
      CHECK(bad_ob.stderr_text.find("OrderBook support disabled") != std::string::npos);
#endif
    }
  }

  // 10. Stage 2B CLI option coverage: --json, --no-html, --html-out, --key, --tol, --rel-tol,
  //     --ignore, --chunk-size, --require-end-marker, and --export-tracedesk on `diff`
  {
    const auto b_path = tmp / "opts_base.jsonl";
    const auto c_path = tmp / "opts_cand.jsonl";
    {
      std::ofstream bf(b_path, std::ios::binary | std::ios::trunc);
      bf << "{\"id\":\"k1\",\"val\":100.0,\"noise\":1}\n"
         << "{\"id\":\"k2\",\"val\":200.0,\"noise\":2}\n"
         << "{\"_end\":true,\"count\":2}\n";
    }
    {
      std::ofstream cf(c_path, std::ios::binary | std::ios::trunc);
      cf << "{\"id\":\"k2\",\"val\":200.5,\"noise\":999}\n"
         << "{\"id\":\"k1\",\"val\":100.2,\"noise\":888}\n"
         << "{\"_end\":true,\"count\":2}\n";
    }

    // 10a. --key + --tol + --ignore + --chunk-size + --require-end-marker + --json + --no-html + --export-tracedesk
    const auto nohtml_dir = tmp / "opts_nohtml";
    const auto td_diff_dir = tmp / "opts_td";
    const auto r1 = run_cli(
        "diff \"" + PathToUtf8(b_path) + "\" \"" + PathToUtf8(c_path) + "\""
        " --key id --tol 1.0 --ignore noise --chunk-size 1 --require-end-marker"
        " --rel-tol 0.01 --field-tol val=0.5 --field-rel-tol val=0.001"
        " --json --no-html --out-dir \"" + PathToUtf8(nohtml_dir) + "\""
        " --export-tracedesk \"" + PathToUtf8(td_diff_dir) + "\"");
    REQUIRE(r1.launched);
    CHECK(r1.exit_code == 0);
    const auto j1 = nlohmann::json::parse(r1.stdout_text, nullptr, false);
    REQUIRE_FALSE(j1.is_discarded());
    CHECK(j1["verdict"] == "MATCH");
    CHECK(j1["chunk_summary"]["chunk_size"] == 1);
    const auto& policy = j1.at("metadata").at("comparison_policy");
    CHECK(policy.at("require_end_marker") == true);
    CHECK(policy.at("chunk_size") == 1);
    CHECK(policy.at("rel_tol") == "0.01");
    CHECK(policy.at("field_abs_tols").at("val") == "0.5");
    CHECK(policy.at("field_rel_tols").at("val") == "0.001");
    CHECK(std::filesystem::exists(nohtml_dir / "report.json"));
    CHECK_FALSE(std::filesystem::exists(nohtml_dir / "report.html"));
    CHECK(std::filesystem::exists(td_diff_dir / "Genesis" / "runs.json"));

    // 10b. --rel-tol + standalone --html-out
    const auto custom_html = tmp / "custom_report.html";
    const auto r2 = run_cli(
        "diff \"" + PathToUtf8(b_path) + "\" \"" + PathToUtf8(c_path) + "\""
        " --key id --rel-tol 0.01 --ignore noise --html-out \"" + PathToUtf8(custom_html) + "\"");
    REQUIRE(r2.launched);
    CHECK(r2.exit_code == 0);
    CHECK(std::filesystem::exists(custom_html));
    CHECK(read_text_file(custom_html).find("<!DOCTYPE html>") != std::string::npos);

    // 10c. --require-end-marker fails with exit 12 when stream lacks _end
    const auto no_end = tmp / "no_end.jsonl";
    {
      std::ofstream nf(no_end, std::ios::binary | std::ios::trunc);
      nf << "{\"id\":\"k1\",\"val\":100.0}\n";
    }
    const auto r3 = run_cli(
        "diff \"" + PathToUtf8(no_end) + "\" \"" + PathToUtf8(no_end) + "\" --require-end-marker");
    REQUIRE(r3.launched);
    CHECK(r3.exit_code == 12);
  }

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}
