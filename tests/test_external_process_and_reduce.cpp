#include <catch_amalgamated.hpp>

#include "replaydelta/core/process/external_process.hpp"
#include "replaydelta/core/trace/diff_engine.hpp"
#include "replaydelta/core/trace/trace_record.hpp"
#include "replaydelta/core/trace/trace_reducer.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <chrono>
#include <filesystem>
#include <limits>

using namespace replaydelta::core;

namespace {

std::filesystem::path make_temp_dir(const std::string& tag) {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = std::filesystem::temp_directory_path() /
                   PathFromUtf8("rd_test_" + tag + "_" + std::to_string(stamp));
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  return dir;
}

std::string quoted_dummy_exe() {
  return "\"" + std::string(REPLAYDELTA_DUMMY_PATH) + "\"";
}

} // namespace

TEST_CASE("Reduction preserves exact numeric dependency groups on disk", "[process_reduce]") {
  std::string err;
  TraceStream trace;
  REQUIRE(LoadTraceFromString(R"([
    {"id":18446744073709551616,"x":1.00000000000000001},
    {"id":18446744073709551617},
    {"id":1.8446744073709551616e19,"trigger":true,"small":1e-500},{"_end":true,"count":3}
  ])", "input", trace, err));
  TraceReduceConfig cfg;
  cfg.dep_key_field = "id";
  const auto reduced = TraceReducer::Reduce(trace.records, cfg, [](const auto& records) {
    return !records.empty() && records.back().data.contains("trigger");
  });
  REQUIRE(reduced.reduced_verified);
  CHECK(reduced.kept_original_lines == std::vector<uint64_t>{1, 3});
  const auto dir = make_temp_dir("exact_reduce");
  for (bool array : {true, false}) {
    const auto path = dir / (array ? "output.json" : "output.jsonl");
    REQUIRE(WriteTraceToFile(path, reduced.reduced_records, true, err, array));
    TraceStream loaded;
    REQUIRE(LoadTraceFromFile(path, loaded, err));
    CHECK(loaded.was_json_array == array);
    REQUIRE(loaded.records.size() == 2);
    CHECK(loaded.declared_end_count == 2);
    CHECK(ExtractScalarKey(loaded.records[0].data, "x") == "n:1.00000000000000001");
    CHECK(ExtractScalarKey(loaded.records[1].data, "id") == "n:18446744073709551616");
    CHECK(ExtractScalarKey(loaded.records[1].data, "small") == "n:0." + std::string(499, '0') + "1");
  }
  std::filesystem::remove_all(dir);
}

TEST_CASE("ParseAndExpandCommandTemplate preserves spaces in placeholders", "[process_reduce]") {
  std::vector<std::string> argv;
  std::string err;
  std::map<std::string, std::string> ph{
      {"input", "C:/dir with spaces/in.jsonl"},
      {"output", "C:/dir with spaces/out.jsonl"}};

  REQUIRE(ParseAndExpandCommandTemplate(
      "\"C:/my app/tool.exe\" --in {input} --out {output} --flag 'a b'", ph, argv, err));
  REQUIRE(argv.size() == 7);
  CHECK(argv[0] == "C:/my app/tool.exe");
  CHECK(argv[2] == "C:/dir with spaces/in.jsonl");
  CHECK(argv[4] == "C:/dir with spaces/out.jsonl");
  CHECK(argv[6] == "a b");

  CHECK_FALSE(ParseAndExpandCommandTemplate("\"unterminated", ph, argv, err));
  CHECK_FALSE(ParseAndExpandCommandTemplate("   ", ph, argv, err));

  // Single-pass placeholder expansion: a value literally containing "{output}" must NOT be re-expanded.
  std::map<std::string, std::string> nested_ph{
      {"input", "/tmp/{output}/in.jsonl"},
      {"output", "/tmp/real_out.jsonl"}};
  REQUIRE(ParseAndExpandCommandTemplate("tool --in {input} --out {output}", nested_ph, argv, err));
  REQUIRE(argv.size() == 5);
  CHECK(argv[2] == "/tmp/{output}/in.jsonl");
  CHECK(argv[4] == "/tmp/real_out.jsonl");

  // Windows UNC double-quoted paths must stay intact (do not collapse \\ unless immediately preceding ").
  REQUIRE(ParseAndExpandCommandTemplate(
      "\"\\\\server\\share\\my tool.exe\" --dir \"C:\\data\\dir\\\\\" --msg \"say \\\"hi\\\"\"",
      {}, argv, err));
  REQUIRE(argv.size() == 5);
  CHECK(argv[0] == "\\\\server\\share\\my tool.exe");
  CHECK(argv[2] == "C:\\data\\dir\\");
  CHECK(argv[4] == "say \"hi\"");
}

TEST_CASE("RunExternalCommand captures stdout, file output, non-zero exit, and timeout", "[process_reduce]") {
  const auto tmp = make_temp_dir("proc");
  const auto in_file = tmp / "in.jsonl";
  const auto out_file = tmp / "out.jsonl";

  TraceStream input_s;
  std::string err;
  REQUIRE(LoadTraceFromString("{\"id\":1,\"val\":5}\n{\"id\":2,\"val\":8,\"trigger\":true}\n",
                              "in", input_s, err));
  REQUIRE(WriteTraceToFile(in_file, input_s.records, true, err));

  // 1. Stdout capture
  {
    ExternalProcessSpec spec;
    spec.command_template = quoted_dummy_exe() + " --in {input} --mode match";
    spec.placeholders["input"] = PathToUtf8(in_file);
    const auto res = RunExternalCommand(spec);
    REQUIRE(res.launched);
    CHECK_FALSE(res.timed_out);
    CHECK(res.exit_code == 0);
    TraceStream parsed;
    REQUIRE(LoadTraceFromString(res.stdout_text, "stdout", parsed, err));
    CHECK(parsed.records.size() == 2);
    CHECK(parsed.has_end_marker);
    CHECK(parsed.records[1].data["result"] == 16);
  }

  // 2. File output capture
  {
    ExternalProcessSpec spec;
    spec.command_template = quoted_dummy_exe() + " --in {input} --out {output} --mode diverge";
    spec.placeholders["input"] = PathToUtf8(in_file);
    spec.placeholders["output"] = PathToUtf8(out_file);
    const auto res = RunExternalCommand(spec);
    REQUIRE(res.launched);
    CHECK(res.exit_code == 0);
    TraceStream parsed;
    REQUIRE(LoadTraceFromFile(out_file, parsed, err));
    CHECK(parsed.records[1].data["result"] == 26); // (8+5)*2
  }

  // 3. Non-zero exit code
  {
    ExternalProcessSpec spec;
    spec.command_template = quoted_dummy_exe() + " --mode fail";
    const auto res = RunExternalCommand(spec);
    REQUIRE(res.launched);
    CHECK(res.exit_code == 7);
    CHECK(res.stderr_text.find("simulated failure") != std::string::npos);
  }

  // 4. Timeout termination
  {
    ExternalProcessSpec spec;
    spec.command_template = quoted_dummy_exe() + " --sleep-ms 5000";
    spec.timeout_ms = 200;
    const auto res = RunExternalCommand(spec);
    REQUIRE(res.launched);
    CHECK(res.timed_out);
  }

  // 5. Missing executable fails launch cleanly (launched == false on both Windows and POSIX)
  {
    ExternalProcessSpec spec;
    spec.command_template = "\"/nonexistent_dir_replaydelta_xyz/no_such_binary_12345\"";
    const auto res = RunExternalCommand(spec);
    CHECK_FALSE(res.launched);
    CHECK(res.exit_code == -1);
    CHECK_FALSE(res.error_message.empty());
  }

  // 6. Output capture cap drains child cleanly without deadlocking and marks stdout_truncated.
  {
    ExternalProcessSpec spec;
    spec.command_template = quoted_dummy_exe() + " --mode emit-large";
    spec.max_output_bytes = 64;
    const auto res = RunExternalCommand(spec);
    REQUIRE(res.launched);
    CHECK_FALSE(res.timed_out);
    CHECK(res.exit_code == 0);
    CHECK(res.stdout_truncated);
    CHECK(res.stdout_text.size() == 64);
  }

  // 7. Huge timeout_ms (UINT64_MAX) is clamped safely without signed overflow UB.
  {
    ExternalProcessSpec spec;
    spec.command_template = quoted_dummy_exe() + " --in {input} --mode match";
    spec.placeholders["input"] = PathToUtf8(in_file);
    spec.timeout_ms = std::numeric_limits<uint64_t>::max();
    const auto res = RunExternalCommand(spec);
    REQUIRE(res.launched);
    CHECK_FALSE(res.timed_out);
    CHECK(res.exit_code == 0);
  }

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}

TEST_CASE("TraceReducer performs dependency-aware minimization and writes runnable minimal trace", "[process_reduce]") {
  const auto tmp = make_temp_dir("reduce");
  const auto cand_in = tmp / "cand.jsonl";
  const auto min_out = tmp / "minimal.jsonl";

  // 8 records where only entity "E3" (create + exec) triggers divergence in dummy_target!
  const std::string raw =
      "{\"seq\":1,\"entity\":\"E1\",\"op\":\"create\",\"val\":1}\n"
      "{\"seq\":2,\"entity\":\"E2\",\"op\":\"create\",\"val\":2}\n"
      "{\"seq\":3,\"entity\":\"E3\",\"op\":\"create\",\"val\":3}\n"
      "{\"seq\":4,\"entity\":\"E1\",\"op\":\"noop\",\"val\":4}\n"
      "{\"seq\":5,\"entity\":\"E4\",\"op\":\"create\",\"val\":5}\n"
      "{\"seq\":6,\"entity\":\"E3\",\"op\":\"exec\",\"val\":6}\n"
      "{\"seq\":7,\"entity\":\"E2\",\"op\":\"noop\",\"val\":7}\n"
      "{\"seq\":8,\"entity\":\"E4\",\"op\":\"noop\",\"val\":8}\n"
      "{\"_end\":true,\"count\":8}\n";

  TraceStream full_s;
  std::string err;
  REQUIRE(LoadTraceFromString(raw, "full.jsonl", full_s, err));
  REQUIRE(full_s.records.size() == 8);

  auto reproduces = [&](const std::vector<TraceRecord>& sub) -> bool {
    std::string sub_err;
    if (!WriteTraceToFile(cand_in, sub, true, sub_err)) return false;

    ExternalProcessSpec bspec;
    bspec.command_template = quoted_dummy_exe() + " --in {input} --mode match";
    bspec.placeholders["input"] = PathToUtf8(cand_in);
    const auto br = RunExternalCommand(bspec);

    ExternalProcessSpec cspec;
    cspec.command_template = quoted_dummy_exe() + " --in {input} --mode diverge";
    cspec.placeholders["input"] = PathToUtf8(cand_in);
    const auto cr = RunExternalCommand(cspec);

    if (!br.launched || !cr.launched || br.exit_code != 0 || cr.exit_code != 0) return false;
    TraceStream bs, cs;
    if (!LoadTraceFromString(br.stdout_text, "b", bs, sub_err)) return false;
    if (!LoadTraceFromString(cr.stdout_text, "c", cs, sub_err)) return false;

    DiffReport rep;
    if (!DiffEngine::Compare(bs, cs, DiffConfig{}, {}, rep, sub_err)) return false;
    return rep.verdict == Verdict::Diff;
  };

  TraceReduceConfig rcfg;
  rcfg.dep_key_field = "entity";
  rcfg.max_evaluations = 100;

  const TraceReduceResult res = TraceReducer::Reduce(full_s.records, rcfg, reproduces);
  REQUIRE(res.reproduced_original);
  REQUIRE(res.reduced_verified);
  CHECK(res.original_record_count == 8);
  CHECK(res.reduced_record_count == 2); // Only E3 create + E3 exec kept!
  REQUIRE(res.reduced_records.size() == 2);
  CHECK(res.reduced_records[0].data["entity"] == "E3");
  CHECK(res.reduced_records[0].data["op"] == "create");
  CHECK(res.reduced_records[1].data["entity"] == "E3");
  CHECK(res.reduced_records[1].data["op"] == "exec");

  // Write minimal runnable file and prove it re-runs directly!
  REQUIRE(WriteTraceToFile(min_out, res.reduced_records, true, err));
  TraceStream reloaded;
  REQUIRE(LoadTraceFromFile(min_out, reloaded, err));
  CHECK(reloaded.records.size() == 2);
  CHECK(reloaded.has_end_marker);
  CHECK(reproduces(reloaded.records));

  // Verify TraceReducer dep-key canonicalization: 1 and 1.0 group together, 1 and "1" stay separate, "" ungrouped.
  {
    TraceStream typed_s;
    REQUIRE(LoadTraceFromString(
        "{\"dep\":1,\"tag\":\"num_a\"}\n"
        "{\"dep\":\"1\",\"tag\":\"str_a\"}\n"
        "{\"dep\":\"\",\"tag\":\"empty_a\"}\n"
        "{\"dep\":1.0,\"tag\":\"num_b\"}\n"
        "{\"dep\":\"\",\"tag\":\"empty_b\"}\n",
        "typed.jsonl", typed_s, err));

    TraceReduceConfig tcfg;
    tcfg.dep_key_field = "dep";
    tcfg.max_evaluations = 50;
    const auto tres = TraceReducer::Reduce(
        typed_s.records, tcfg,
        [](const std::vector<TraceRecord>& sub) -> bool {
          bool has_a = false;
          bool has_b = false;
          for (const auto& r : sub) {
            if (r.data["tag"] == "num_a") has_a = true;
            if (r.data["tag"] == "num_b") has_b = true;
          }
          return has_a && has_b;
        });
    REQUIRE(tres.reproduced_original);
    REQUIRE(tres.reduced_verified);
    // Only the numeric 1 / 1.0 pair stays grouped; "1" and both "" records are dropped!
    REQUIRE(tres.reduced_records.size() == 2);
    CHECK(tres.reduced_records[0].data["tag"] == "num_a");
    CHECK(tres.reduced_records[1].data["tag"] == "num_b");
  }

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}

TEST_CASE("Stage 2B coverage: working_dir, >128KB simultaneous stdout+stderr deadlock stress, and TraceReducer edge cases", "[process_reduce]") {
  const auto tmp = make_temp_dir("stage2b");
  std::string err;

  // 1. working_dir (--cwd): child reads relative input file located inside working_dir
  {
    const auto sub_cwd = tmp / "sub_cwd";
    std::error_code ec;
    std::filesystem::create_directories(sub_cwd, ec);
    REQUIRE_FALSE(ec);

    TraceStream s;
    REQUIRE(LoadTraceFromString("{\"id\":1,\"val\":7}\n", "in", s, err));
    REQUIRE(WriteTraceToFile(sub_cwd / "local_in.jsonl", s.records, true, err));

    ExternalProcessSpec spec;
    spec.working_dir = sub_cwd;
    spec.command_template = quoted_dummy_exe() + " --in local_in.jsonl --mode match";
    const auto res = RunExternalCommand(spec);
    REQUIRE(res.launched);
    CHECK(res.exit_code == 0);
    TraceStream parsed;
    REQUIRE(LoadTraceFromString(res.stdout_text, "out", parsed, err));
    REQUIRE(parsed.records.size() == 1);
    CHECK(parsed.records[0].data["result"] == 14);
  }

  // 2. Simultaneous >128 KB stdout + >128 KB stderr must drain concurrently without pipe deadlock
  {
    ExternalProcessSpec spec;
    spec.command_template = quoted_dummy_exe() + " --noise-kb 160";
    spec.timeout_ms = 15000;
    const auto res = RunExternalCommand(spec);
    REQUIRE(res.launched);
    CHECK_FALSE(res.timed_out);
    CHECK(res.exit_code == 0);
    CHECK_FALSE(res.stdout_truncated);
    CHECK_FALSE(res.stderr_truncated);
    CHECK(res.stdout_text.size() == 160u * 1024u);
    CHECK(res.stderr_text.size() == 160u * 1024u);
  }

  // 3. TraceReducer edge cases: empty trace, non-reproducing trace, max_evaluations cap, dep_key=nullopt
  {
    // 3a. Empty trace
    const auto empty_res = TraceReducer::Reduce(
        {}, TraceReduceConfig{},
        [](const std::vector<TraceRecord>&) { return true; });
    CHECK_FALSE(empty_res.reproduced_original);
    CHECK_FALSE(empty_res.error_message.empty());

    // Build 16 records where record 11 triggers
    std::string raw;
    for (int i = 1; i <= 16; ++i) {
      raw += "{\"seq\":" + std::to_string(i) + (i == 11 ? ",\"boom\":true" : "") + "}\n";
    }
    TraceStream s;
    REQUIRE(LoadTraceFromString(raw, "sixteen", s, err));
    REQUIRE(s.records.size() == 16);

    // 3b. Non-reproducing trace returns !reproduced_original and preserves original records
    const auto norepro = TraceReducer::Reduce(
        s.records, TraceReduceConfig{},
        [](const std::vector<TraceRecord>&) { return false; });
    CHECK_FALSE(norepro.reproduced_original);
    CHECK(norepro.reduced_records.size() == 16);

    // 3c. max_evaluations cap bounds total oracle evaluations strictly
    TraceReduceConfig cap_cfg;
    cap_cfg.max_evaluations = 4;
    const auto capped = TraceReducer::Reduce(
        s.records, cap_cfg,
        [](const std::vector<TraceRecord>& sub) {
          for (const auto& r : sub) {
            if (r.data.value("boom", false)) return true;
          }
          return false;
        });
    CHECK(capped.reproduced_original);
    CHECK(capped.evaluations <= 4);

    // 3d. dep_key = std::nullopt reduces line-by-line to the single triggering record
    TraceReduceConfig line_cfg;
    line_cfg.dep_key_field = std::nullopt;
    line_cfg.max_evaluations = 100;
    const auto line_res = TraceReducer::Reduce(
        s.records, line_cfg,
        [](const std::vector<TraceRecord>& sub) {
          for (const auto& r : sub) {
            if (r.data.value("boom", false)) return true;
          }
          return false;
        });
    REQUIRE(line_res.reproduced_original);
    REQUIRE(line_res.reduced_verified);
    REQUIRE(line_res.reduced_records.size() == 1);
    CHECK(line_res.reduced_records[0].data["seq"] == 11);
  }

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}
