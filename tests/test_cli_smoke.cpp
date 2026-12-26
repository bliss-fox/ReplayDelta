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
    CHECK(is_clean_ascii_text(res.stdout_text));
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
        " --json --no-html --out-dir \"" + PathToUtf8(nohtml_dir) + "\""
        " --export-tracedesk \"" + PathToUtf8(td_diff_dir) + "\"");
    REQUIRE(r1.launched);
    CHECK(r1.exit_code == 0);
    const auto j1 = nlohmann::json::parse(r1.stdout_text, nullptr, false);
    REQUIRE_FALSE(j1.is_discarded());
    CHECK(j1["verdict"] == "MATCH");
    CHECK(j1["chunk_summary"]["chunk_size"] == 1);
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
