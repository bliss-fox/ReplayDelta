#include <catch_amalgamated.hpp>

#include "replaydelta/core/process/external_process.hpp"
#include "replaydelta/core/trace/trace_record.hpp"
#include "replaydelta/core/util/sha256.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

// Both executions break the same rule. Removing event 2 still breaks it for
// event 4 but changes the observed result from 12 to 2.
constexpr char input[] =
    R"({"eid":"1","trigger":true,"noise":1,"val":1})" "\n"
    R"({"eid":"2","entity":"A","op":"create","noise":0})" "\n"
    R"({"eid":"3","noise":0})" "\n"
    R"({"eid":"4","entity":"A","op":"exec","input":{"route":"resume"},"noise":0,"val":1})" "\n"
    R"({"_end":true,"count":4})" "\n";
constexpr char selector[] = R"({
  "side":"candidate","rule_id":"no_execution",
  "fields":{"eid":"4","entity":"A","op":"exec","input.route":"resume","result":12.0}
})";

struct IncidentFixture {
  std::filesystem::path dir = std::filesystem::temp_directory_path() /
      ("rd_incident_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

  IncidentFixture() {
    REQUIRE(std::filesystem::create_directory(dir));
    write("input.jsonl", input);
    write("selector.json", selector);
    write("rules.json", R"([{"id":"noise","kind":"bounds","field":"noise","max":0},
                            {"id":"no_execution","kind":"bounds","field":"result","max":0}])");
  }

  ~IncidentFixture() {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }

  void write(const std::string& name, const std::string& data) const {
    std::ofstream file(dir / name, std::ios::binary);
    REQUIRE((file << data).good());
  }

  replaydelta::core::ExternalProcessResult run(
      const std::string& options = "--rules rules.json --out short.jsonl") const {
    replaydelta::core::ExternalProcessSpec spec;
    const std::string dummy = REPLAYDELTA_DUMMY_PATH;
    spec.working_dir = dir;
    spec.timeout_ms = 30000;
    spec.command_template = "\"" + std::string(REPLAYDELTA_CLI_PATH) + "\" reduce"
        " --input input.jsonl --key eid --preserve-incident selector.json"
        " --baseline-cmd \"'" + dummy + "' --in {input} --mode match\""
        " --candidate-cmd \"'" + dummy + "' --in {input} --mode diverge --out {output}\""
        " --out-dir report --no-html " + options;
    auto result = replaydelta::core::RunExternalCommand(spec);
    REQUIRE(result.launched);
    REQUIRE_FALSE(result.timed_out);
    return result;
  }
};

} // namespace

TEST_CASE_METHOD(IncidentFixture, "Incident reduction preserves the selected request and its prerequisite",
                 "[acceptance][incident]") {
  const auto result = run("--rules rules.json --out short.jsonl --require-end-marker");
  INFO(result.stderr_text);
  REQUIRE(result.exit_code == 11);
  replaydelta::core::TraceStream trace;
  std::string error;
  REQUIRE(replaydelta::core::LoadTraceFromFile(dir / "short.jsonl", trace, error));
  REQUIRE(trace.records.size() == 2);
  CHECK(trace.records[0].data.at("eid") == "2");
  CHECK(trace.records[1].data.at("eid") == "4");
  CHECK(trace.has_end_marker);
  CHECK_FALSE(trace.end_marker_count_mismatch);
  std::ifstream file(dir / "report/report.json");
  const auto report = nlohmann::json::parse(file);
  CHECK(report.at("reduction").at("reduced_verified") == true);
  CHECK(report.at("reduction").at("kept_original_lines") == nlohmann::json::array({2, 4}));
  const auto& witness = report.at("metadata").at("preserved_incident");
  CHECK(witness.at("side") == "candidate");
  CHECK(witness.at("rule_id") == "no_execution");
  CHECK(witness.at("field") == "result");
  CHECK(witness.at("record_index") == 2);
  CHECK(witness.at("selector_sha256") == replaydelta::core::sha256_hex(selector));
  CHECK(replaydelta::core::sha256_file_hex(dir / "input.jsonl", error) ==
        replaydelta::core::sha256_hex(input));
}

TEST_CASE_METHOD(IncidentFixture, "Incident selection requires a unique, typed witness on one row",
                 "[acceptance][incident]") {
  auto spec = nlohmann::json::parse(selector);
  std::string exact_spec;
  SECTION("wrong side") { spec["side"] = "baseline"; }
  SECTION("wrong rule") { spec["rule_id"] = "noise"; }
  SECTION("missing field") { spec["fields"]["input.missing"] = "resume"; }
  SECTION("different scalar type") { spec["fields"]["eid"] = 4; }
  SECTION("different context") { spec["fields"]["input.route"] = "retry"; }
  SECTION("multiple matches") { spec["fields"] = {{"result", 12}}; }
  SECTION("distinct decimals") {
    exact_spec = R"({"side":"candidate","rule_id":"no_execution",
        "fields":{"eid":"4","result":12.00000000000000000000000001}})";
  }
  write("selector.json", exact_spec.empty() ? spec.dump() : exact_spec);
  const auto result = run();
  INFO(result.stderr_text);
  CHECK(result.exit_code == 2);
  CHECK(result.stderr_text.find("--preserve-incident") != std::string::npos);
  CHECK_FALSE(std::filesystem::exists(dir / "short.jsonl"));
  CHECK_FALSE(std::filesystem::exists(dir / "report/report.json"));
}

TEST_CASE_METHOD(IncidentFixture, "Incident reduction rejects invalid selectors and conflicting flags",
                 "[acceptance][incident]") {
  std::string options = "--rules rules.json --out short.jsonl";
  SECTION("unrecognized key") {
    write("selector.json", R"({"side":"candidate","rule_id":"no_execution",
        "fields":{"eid":"4"},"route":"resume"})");
  }
  SECTION("repeated field") {
    write("selector.json", R"({"side":"candidate","rule_id":"no_execution",
        "fields":{"eid":"1","eid":"4"}})");
  }
  SECTION("empty fields") {
    write("selector.json", R"({"side":"candidate","rule_id":"no_execution","fields":{}})");
  }
  SECTION("null field") {
    write("selector.json", R"({"side":"candidate","rule_id":"no_execution","fields":{"eid":null}})");
  }
  SECTION("incomplete input") { write("input.jsonl", std::string(input) + "{\"eid\":\"5\"}\n"); }
  SECTION("missing rules") { options = "--out short.jsonl"; }
  SECTION("weakened signature") { options += " --match-verdict-only"; }
  SECTION("repeated selector") { options += " --preserve-incident selector.json"; }
  SECTION("selector alias") { options = "--rules rules.json --out selector.json"; }
  SECTION("original alias") { options = "--rules rules.json --out input.jsonl"; }
  std::string error;
  const auto original = replaydelta::core::sha256_file_hex(dir / "input.jsonl", error);
  const auto policy = replaydelta::core::sha256_file_hex(dir / "selector.json", error);
  const auto result = run(options);
  INFO(result.stderr_text);
  CHECK(result.exit_code == 2);
  CHECK_FALSE(std::filesystem::exists(dir / "short.jsonl"));
  CHECK_FALSE(std::filesystem::exists(dir / "report/report.json"));
  CHECK(replaydelta::core::sha256_file_hex(dir / "input.jsonl", error) == original);
  CHECK(replaydelta::core::sha256_file_hex(dir / "selector.json", error) == policy);
}

TEST_CASE_METHOD(IncidentFixture, "Incident matching uses the full stream beyond the report row limit",
                 "[acceptance][incident]") {
  std::string rows;
  for (int i = 1; i <= 501; ++i) {
    rows += "{\"eid\":" + std::to_string(i) + ",\"val\":1,\"noise\":0}\n";
  }
  write("input.jsonl", rows);
  write("selector.json", R"({"side":"baseline","rule_id":"no_execution","fields":{"eid":501}})");
  const auto result = run("--rules rules.json --out short.jsonl --max-evals 1");
  INFO(result.stderr_text);
  REQUIRE(result.exit_code == 11);
  std::ifstream file(dir / "report/report.json");
  const auto report = nlohmann::json::parse(file);
  CHECK(report.at("records_truncated") == true);
  CHECK(report.at("metadata").at("preserved_incident").at("record_index") == 501);
}
