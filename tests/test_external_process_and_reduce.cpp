#include <catch_amalgamated.hpp>

#include "replaydelta/core/process/external_process.hpp"
#include "replaydelta/core/trace/diff_engine.hpp"
#include "replaydelta/core/trace/trace_record.hpp"
#include "replaydelta/core/trace/trace_reducer.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <chrono>
#include <filesystem>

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

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}
