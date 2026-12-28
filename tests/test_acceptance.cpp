#include <catch_amalgamated.hpp>

#include "replaydelta/acceptance/verify.hpp"
#include "replaydelta/core/process/external_process.hpp"
#include "replaydelta/core/util/exact_json.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using replaydelta::acceptance::Verify;
using replaydelta::core::sha256_hex;

std::string read_bytes(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  REQUIRE(file.good());
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

const fs::path examples = replaydelta::core::PathFromUtf8(REPLAYDELTA_SOURCE_DIR) / "cases" / "approval";

struct Approval {
  std::string plan = read_bytes(examples / "plan.json");
  Json good = Json::parse(read_bytes(examples / "fixed.json"));
  Json verdict() const { return Verify(plan, good.dump()); }
  Json& first() { return good["cases"][0]; }
  Json& obs() { return first()["observed"]; }
  void change_plan(const Json& updated) {
    plan = updated.dump();
    good["plan_sha256"] = sha256_hex(plan);
  }
};

std::string evidence(const std::string& plan, const std::string& observation) {
  return R"({"schema_version":"rd.evidence.v1","plan_id":"g","revision":"1","run_id":"x","plan_sha256":")"
       + sha256_hex(plan) + R"(","complete":true,"cases":[{"id":"one","input":{},"observed":)"
       + observation + "}]}";
}

struct ReviewDirectory {
  fs::path dir = fs::temp_directory_path() /
      ("rd_verify_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::string args = "--plan plan.json --candidate fixed.json ";

  ReviewDirectory() {
    REQUIRE(fs::create_directory(dir));
    for (const auto* file : {"plan.json","baseline.json","candidate.json","fixed.json"}) {
      fs::copy_file(examples / file, dir / file);
    }
  }

  ~ReviewDirectory() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }

  void run(const std::string& options, int expected) const {
    replaydelta::core::ExternalProcessSpec spec;
    spec.working_dir = dir;
    spec.timeout_ms = 30000;
    spec.command_template = "\"" + std::string(REPLAYDELTA_CLI_PATH) + "\" verify " + options;
    const auto result = replaydelta::core::RunExternalCommand(spec);
    INFO(options);
    INFO(result.stderr_text);
    REQUIRE(result.launched);
    REQUIRE_FALSE(result.timed_out);
    REQUIRE(result.exit_code == expected);
    if (options.find("--json") != std::string::npos && expected != 2) {
      CHECK(Json::parse(result.stdout_text).at("exit_code") == expected);
    }
  }
};
} // namespace

TEST_CASE_METHOD(Approval, "Candidate is judged independently even when the old build also fails",
                 "[acceptance]") {
  const auto old = read_bytes(examples / "baseline.json");
  const auto next = read_bytes(examples / "candidate.json");
  const auto pair = Verify(plan, next, old);
  CHECK(pair.at("verdict") == "FAIL");
  CHECK(pair.at("exit_code") == 11);
  CHECK(pair.at("baseline").at("counts").at("FAIL") == 1);
  CHECK(pair.at("candidate").at("counts").at("FAIL") == 2);
  CHECK(pair.at("cases")[2].at("relation") == "REGRESSION");
  CHECK(pair.at("cases")[4].at("relation") == "BOTH_FAIL");
  CHECK(pair.at("routes")[0].at("disposition") == "ELIGIBLE");
  CHECK(pair.at("routes")[1].at("disposition") == "KEEP_BASELINE");
  CHECK(pair.at("routes")[2].at("disposition") == "HOLD");
  CHECK(Verify(plan, old, old).at("exit_code") == 11);
  CHECK(Verify(plan, next).at("cases")[2].at("disposition") == "HOLD");
  const auto recovered = Verify(plan, good.dump(), next);
  CHECK(recovered.at("exit_code") == 0);
  CHECK(recovered.at("cases")[4].at("relation") == "RECOVERED");
  CHECK(verdict().at("baseline").is_null());
  CHECK(verdict().at("cases")[0].at("relation") == "CANDIDATE_ONLY");
  CHECK(pair.dump().find("team-A") == std::string::npos);
  CHECK(pair.dump().find("paused-locked") == std::string::npos);
}

TEST_CASE_METHOD(Approval, "Coverage belongs to the receiver and exact input must match",
                 "[acceptance]") {
  SECTION("missing reject on both sides") { good["cases"].erase(1); }
  SECTION("duplicate evidence") { const auto copy = first(); good["cases"].push_back(copy); }
  SECTION("unexpected evidence") { auto copy = first(); copy["id"] = "extra"; good["cases"].push_back(copy); }
  SECTION("no completion declaration") { good.erase("complete"); }
  SECTION("false completion") { good["complete"] = false; }
  SECTION("coercion cannot certify completion") { good["complete"] = 1; }
  SECTION("missing digest") { good.erase("plan_sha256"); }
  SECTION("invalid digest") { good["plan_sha256"] = "?"; }
  SECTION("missing input") { first().erase("input"); }
  SECTION("missing observations") { first().erase("observed"); }
  SECTION("missing effects") { obs().erase("effects"); }
  SECTION("unobserved rejection") { good["cases"][1]["observed"]["effects"] = nullptr; }
  SECTION("nonterminal") { obs()["status"] = "pending"; }
  SECTION("unreadable effect") { obs()["effects"][0] = false; }
  SECTION("partial effect") { obs()["effects"][0].erase("recipient"); }
  SECTION("malformed digest in observation") { obs()["effects"][0]["content_sha256"] = "short"; }
  const auto report = Verify(plan, good.dump(), good.dump());
  CHECK(report.at("verdict") == "UNKNOWN");
  CHECK(report.at("exit_code") == 12);
  CHECK(report.at("routes")[0].at("disposition") == "NEED_EVIDENCE");
}

TEST_CASE_METHOD(Approval, "Changed inputs do not count as a successful rerun", "[acceptance]") {
  SECTION("plan id") { good["plan_id"] = "other"; }
  SECTION("revision") { good["revision"] = "2"; }
  SECTION("whitespace changes plan bytes") { plan += "\n"; }
  SECTION("decision") { first()["input"]["decision"] = "reject"; }
  SECTION("checkpoint") { first()["input"]["checkpoint"] = "later"; }
  SECTION("extra context") { first()["input"]["extra"] = 1; }
  SECTION("receipt and dispatch are both replaced") {
    first()["input"]["receipt"]["recipient"] = "B";
    obs()["effects"][0]["recipient"] = "B";
  }
  const auto result = Verify(plan, good.dump(), good.dump());
  CHECK(result.at("verdict") == "CHANGED");
  CHECK(result.at("exit_code") == 12);
  CHECK(result.at("routes")[0].at("disposition") == "RECONFIRM");
}

TEST_CASE_METHOD(Approval, "Observe action identity, count and completion independently",
                 "[acceptance]") {
  SECTION("digest changed under same revision") { obs()["effects"][0]["content_sha256"] = std::string(64,'1'); }
  SECTION("revision changed") { obs()["effects"][0]["revision"] = "R18"; }
  SECTION("wrong recipient") { obs()["effects"][0]["recipient"] = "B"; }
  SECTION("repeated action") { const auto copy = obs()["effects"][0]; obs()["effects"].push_back(copy); }
  SECTION("action omitted") { obs()["effects"] = Json::array(); }
  SECTION("false terminal status") { obs()["status"] = "declined"; }
  SECTION("action after rejection") { good["cases"][1]["observed"]["effects"] = obs()["effects"]; }
  obs()["verified"] = true;
  CHECK(verdict().at("exit_code") == 11);
  CHECK(verdict().at("routes")[0].at("disposition") == "HOLD");
}

TEST_CASE_METHOD(Approval, "Approval recommendations require both decisions and an original receipt",
                 "[acceptance]") {
  auto spec = Json::parse(plan);
  SECTION("one planned decision may pass on its own") {
    spec["cases"].erase(1);
    good["cases"].erase(1);
    change_plan(spec);
    const auto report = verdict();
    CHECK(report.at("exit_code") == 0);
    CHECK(report.at("routes")[0].at("both_decisions") == false);
    CHECK(report.at("routes")[0].at("disposition") == "NEED_EVIDENCE");
  }
  SECTION("missing receipt never inferred from effects") {
    for (int i : {0, 1}) {
      spec["cases"][i]["input"]["receipt"] = nullptr;
      good["cases"][i]["input"]["receipt"] = nullptr;
    }
    change_plan(spec);
    CHECK(verdict().at("exit_code") == 12);
    CHECK(verdict().at("routes")[0].at("disposition") == "RECONFIRM");
  }
  SECTION("conflicting receipts") {
    spec["cases"][0]["input"]["receipt"]["recipient"] = "other";
    change_plan(spec);
    CHECK_THROWS(verdict());
  }
  SECTION("branches from distinct snapshots cannot certify one pending task") {
    for (int i : {0, 1}) {
      spec["cases"][i]["input"]["snapshot_sha256"] = std::string(64, i ? 'a' : 'b');
      good["cases"][i]["input"] = spec["cases"][i]["input"];
    }
    change_plan(spec);
    CHECK_THROWS_AS(verdict(), std::invalid_argument);
  }
  SECTION("old build must pass the other branch too") {
    auto old = good;
    old["cases"][1]["observed"]["status"] = "done";
    obs()["effects"] = Json::array();
    CHECK(Verify(plan, good.dump(), old.dump()).at("routes")[0].at("disposition") == "HOLD");
  }
  SECTION("incomplete baseline must not block a complete passing candidate") {
    auto old = good;
    old["complete"] = false;
    CHECK(Verify(plan, good.dump(), old.dump()).at("exit_code") == 0);
  }
}

TEST_CASE_METHOD(Approval, "Invalid or ambiguous requirements cannot produce a verdict", "[acceptance]") {
  auto spec = Json::parse(plan);
  SECTION("empty plan") { spec["cases"] = Json::array(); }
  SECTION("unknown profile") { spec["profile"] = "approvals"; }
  SECTION("discarded required policy") { spec["minimum"] = 1; }
  SECTION("missing receipt field") { spec["cases"][0]["input"].erase("receipt"); }
  SECTION("bad decision") { spec["cases"][0]["input"]["decision"] = "maybe"; }
  SECTION("bad digest") { spec["cases"][0]["input"]["receipt"]["content_sha256"] = "abc"; }
  SECTION("duplicate cases") { spec["cases"][1]["id"] = spec["cases"][0]["id"]; }
  SECTION("bad schema") { good["schema_version"] = "rd.evidence.v2"; }
  SECTION("producer verdict") { good["verdict"] = "PASS"; }
  change_plan(spec);
  CHECK_THROWS(verdict());
}

TEST_CASE("Generic requirements use escaped JSON pointers and exact numeric boundaries", "[acceptance]") {
  const std::string plan = R"({"schema_version":"rd.plan.v1","id":"g","revision":"1","profile":"generic",
    "cases":[{"id":"one","input":{},"checks":[
    {"id":"recipient","path":"/a~1b/0/~0","equals":{"k":[true,18446744073709551618]}},
    {"id":"cap","path":"/v","min":0,"max":0.10000000000000000000001}]}]})";
  const std::string data = R"({"a/b":[{"~":{"k":[true,18446744073709551618]}}],"v":0.10000000000000000000001,"ui":"ignore"})";
  const auto check = [&](const std::string& body) { return Verify(plan, evidence(plan, body)); };
  CHECK(check(data).at("exit_code") == 0);
  auto high = data;
  high.replace(high.find("001,"), 3, "002");
  CHECK(check(high).at("exit_code") == 11);
  auto other = data;
  other.replace(other.find("618]"), 3, "619");
  CHECK(check(other).at("exit_code") == 11);
  const auto mixed = check(R"({"a/b":[],"v":-1})");
  CHECK(mixed.at("verdict") == "UNKNOWN");
  CHECK(mixed.at("cases")[0].at("candidate").at("checks")[1].at("status") == "FAIL");
  CHECK(check(R"({"v":"0"})").at("exit_code") == 12);
  CHECK(check(R"({"v":null})").at("exit_code") == 12);
}

TEST_CASE("Unresolvable array indices are missing evidence", "[acceptance]") {
  for (const char* token : {"", "01", "-", "999999999999999999999999", "word"}) {
    const auto plan = std::string(R"({"schema_version":"rd.plan.v1","id":"g","revision":"1",
      "profile":"generic","cases":[{"id":"one","input":{},"checks":[{"id":"n","path":"/a/)")
      + token + R"(","equals":true}]}]})";
    CHECK(Verify(plan, evidence(plan, R"({"a":[true]})")).at("exit_code") == 12);
  }
}

TEST_CASE("Reject malformed generic checks and duplicate keys while retaining legacy parsing", "[acceptance]") {
  for (const char* check : {R"({"id":"n","path":"/v","min":4,"max":3})",
                            R"({"id":"n","path":"/v","max":"1"})",
                            R"({"id":"n","path":"/v","max":0,"equals":0})",
                            R"({"id":"n","path":"/v","equals":null})",
                            R"({"id":"n","path":"/~2","equals":0})",
                            R"({"id":"n","path":"v","equals":0})",
                            R"({"id":"n","path":"/v"})"}) {
    const std::string plan = std::string(R"({"schema_version":"rd.plan.v1","id":"g","revision":"1",
      "profile":"generic","cases":[{"id":"one","input":{},"checks":[)") + check + "]}]}";
    CHECK_THROWS_AS(Verify(plan, evidence(plan, "{}")), std::invalid_argument);
  }
  const auto duplicate = R"({"x":[{"a":0.1,"\u0061":0.2}]})";
  CHECK(replaydelta::core::ParseUniqueJson(duplicate).is_discarded());
  CHECK_FALSE(replaydelta::core::ParseExactJson(duplicate).is_discarded());
  CHECK(replaydelta::core::ParseUniqueJson(std::string(150, '[')+std::string(150, ']')).is_discarded());
}

TEST_CASE_METHOD(Approval, "Batch counts and individual outcomes are not limited by the diff UI cap",
                 "[acceptance]") {
  auto spec = Json::parse(plan);
  auto task = spec["cases"][0];
  auto row = first();
  spec["cases"].clear();
  good["cases"].clear();
  for (int i = 0; i < 1000; ++i) {
    task["id"] = row["id"] = std::to_string(i);
    if (i == 300) row["observed"]["effects"].clear();
    spec["cases"].push_back(task);
    good["cases"].push_back(row);
  }
  change_plan(spec);
  const auto report = verdict();
  CHECK(report.at("candidate").at("counts").at("FAIL") == 700);
  CHECK(report.at("cases").size() == 1000);
  CHECK(report.at("cases").back().at("candidate").at("status") == "FAIL");
}

TEST_CASE_METHOD(ReviewDirectory, "CLI exports minimal reports and explicitly portable evidence",
                 "[acceptance]") {
  run(args + "--out-dir public --json", 0);
  CHECK_FALSE(fs::exists(dir / "public/bundle"));
  CHECK(read_bytes(dir / "public/report.html").find("team-A") == std::string::npos);
  run(args + "--out-dir public", 2);
  run("--plan plan.json --candidate candidate.json --baseline baseline.json --bundle --out-dir bad --json", 11);
  fs::rename(dir / "bad/bundle", dir / "handoff");
  run("--recheck handoff --out-dir handoff/nested/review", 2);
  CHECK_FALSE(fs::exists(dir / "handoff/nested"));
  run("--recheck handoff --out-dir again --bundle", 11);
  CHECK(read_bytes(dir / "bad/report.json") == read_bytes(dir / "again/report.json"));
  std::ofstream(dir / "handoff/extra.txt") << "other";
  run("--recheck handoff --out-dir extra", 2);
  fs::remove(dir / "handoff/extra.txt");
  std::ofstream(dir / "handoff/candidate.json", std::ios::app) << " ";
  run("--recheck handoff --out-dir altered", 2);
  CHECK_FALSE(fs::exists(dir / "altered/report.json"));
}

TEST_CASE_METHOD(ReviewDirectory, "Receiver pin survives a recheck and invalid options fail closed",
                 "[acceptance]") {
  run(args + "--out-dir drift --bundle --plan-sha256 " + std::string(64,'a'), 12);
  run("--recheck drift/bundle --out-dir repeat", 12);
  const auto repeat = Json::parse(read_bytes(dir / "repeat/report.json"));
  CHECK(repeat.at("pinned") == false);
  CHECK(repeat.at("recorded_pin_only") == true);
  run("--recheck drift/bundle --out-dir other --plan-sha256 " + sha256_hex(read_bytes(dir/"plan.json")), 2);
  run(args + "--recheck drift/bundle --out-dir conflict", 2);
  run(args + "--plan-sha256 BAD --out-dir wrong", 2);
  run(args + "--bundle --bundle --out-dir duplicate", 2);
  run(args + "--candidate fixed.json --out-dir duplicate", 2);
  run(args + "--json", 2);
  run(args + "--unknown --out-dir invalid", 2);
}
