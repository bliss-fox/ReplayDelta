#include <catch_amalgamated.hpp>

#include "replaydelta/adapters/genesis/genesis_plugin.hpp"
#include "replaydelta/core/trace/rule_engine.hpp"
#include "replaydelta/core/util/exact_json.hpp"
#include "replaydelta/core/util/utf8_path.hpp"
#include "replaydelta/protocols/tracedesk/tracedesk_exporter.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>

using namespace replaydelta::adapters::genesis;
using namespace replaydelta::core;
using namespace replaydelta::protocols::tracedesk;

namespace {

std::filesystem::path plate_world_path() {
  return PathFromUtf8(REPLAYDELTA_SOURCE_DIR) /
         PathFromUtf8("cases/genesis_plate_pivot/genesis_world_run.json");
}

std::filesystem::path make_temp_dir(const std::string& tag) {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = std::filesystem::temp_directory_path() /
                   PathFromUtf8("rd_gen_test_" + tag + "_" + std::to_string(stamp));
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  return dir;
}

void write_json(const std::filesystem::path& p, const nlohmann::json& j) {
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  REQUIRE(out.good());
  out << j.dump(2);
}

} // namespace

TEST_CASE("GenesisPlugin compares real falling-plate fixture with causal isolation", "[genesis_tracedesk]") {
  // 1. Isolated rev 1 vs rev 2 with --vary pivot_x_mm -> DIFF (exit 10), 0 confounded
  {
    GenesisCompareOptions opts;
    opts.baseline_world_json = plate_world_path();
    opts.baseline_revision = 1;
    opts.candidate_revision = 2;
    opts.vary_params = {"pivot_x_mm"};

    DiffReport rep;
    std::string err;
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    CHECK(rep.exit_code == 10);
    CHECK(rep.aligned_record_count == 81);
    CHECK(rep.not_comparable_reasons.empty());
    CHECK(rep.violations.empty());
    CHECK(rep.metadata["genesis"]["confounded_params"].empty());
    CHECK_FALSE(rep.metadata["genesis"]["observed_varied_params"].empty());
  }

  // 2. Without --vary pivot_x_mm -> confounded -> NOT_COMPARABLE (exit 12)
  {
    GenesisCompareOptions opts;
    opts.baseline_world_json = plate_world_path();
    opts.baseline_revision = 1;
    opts.candidate_revision = 2;

    DiffReport rep;
    std::string err;
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK(rep.exit_code == 12);
    CHECK_FALSE(rep.metadata["genesis"]["confounded_params"].empty());
  }

  // 3. Same revision vs itself -> MATCH (exit 0)
  {
    GenesisCompareOptions opts;
    opts.baseline_world_json = plate_world_path();
    opts.baseline_revision = 1;
    opts.candidate_revision = 1;

    DiffReport rep;
    std::string err;
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::Match);
    CHECK(rep.exit_code == 0);
  }
}

TEST_CASE("Genesis detects undeclared scalar settings and exports each revision's backend and clock",
          "[genesis_tracedesk]") {
  const auto tmp = make_temp_dir("scalar_config");
  GenesisCompareOptions opts;
  opts.baseline_world_json = tmp / "world.json";
  const nlohmann::json baseline{
      {"revision", 1}, {"status", "completed"}, {"backend", "cpu"}, {"clock", "fixed"},
      {"trajectory", nlohmann::json::array({{{"step", 0}, {"x", 2}}})}};
  auto candidate = baseline;
  candidate["revision"] = 2;
  candidate["backend"] = "cuda";
  auto write_world = [&] {
    write_json(opts.baseline_world_json, {{"records", nlohmann::json::array({baseline, candidate})}});
  };
  write_world();

  std::string err;
  DiffReport rep;
  REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
  CHECK(rep.verdict == Verdict::NotComparable);
  CHECK(rep.exit_code == 12);
  CHECK(rep.total_diff_records == 0);
  CHECK(rep.metadata["genesis"]["parameter_count_baseline"] == 2);
  CHECK(rep.metadata["genesis"]["confounded_params"] == nlohmann::json::array({"backend"}));
  CHECK(rep.metadata["genesis"]["parameter_diffs"][0]["baseline"] == "cpu");
  CHECK(rep.metadata["genesis"]["parameter_diffs"][0]["candidate"] == "cuda");

  opts.vary_params = {"backend"};
  REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
  CHECK(rep.verdict == Verdict::Match);
  CHECK(rep.metadata["genesis"]["observed_varied_params"] == nlohmann::json::array({"backend"}));

  candidate["clock"] = 250;
  write_world();
  REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
  CHECK(rep.verdict == Verdict::NotComparable);
  CHECK(rep.metadata["genesis"]["confounded_params"] == nlohmann::json::array({"clock"}));
  // A generic rule label in imported metadata must not shadow the actual candidate backend.
  rep.metadata["candidate_rule"] = "other";
  TraceDeskExportResult td;
  REQUIRE(TraceDeskExporter::Export(rep, tmp / "blocked", td, err));
  {
    std::ifstream in(td.runs_json_path, std::ios::binary);
    const auto doc = nlohmann::json::parse(in);
    CHECK(doc["closed"] == false);
    CHECK(doc["runs"][0]["complete"] == false);
    CHECK(doc["runs"][1]["complete"] == false);
    CHECK(doc["runs"][0]["rule"] == "cpu");
    CHECK(doc["runs"][1]["rule"] == "cuda");
    CHECK(doc["runs"][0]["clock"] == "fixed");
    CHECK(doc["runs"][1]["clock"] == "250");
  }

  opts.vary_params.push_back("clock");
  REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
  CHECK(rep.verdict == Verdict::Match);
  // Older reports can lack the per-revision descriptors.
  rep.metadata["genesis"].erase("candidate_backend");
  rep.metadata["genesis"]["candidate_clock"] = "";
  REQUIRE(TraceDeskExporter::Export(rep, tmp / "legacy", td, err));
  {
    std::ifstream in(td.runs_json_path, std::ios::binary);
    const auto doc = nlohmann::json::parse(in);
    CHECK(doc["closed"] == true);
    CHECK(doc["runs"][1]["rule"] == "cpu");
    CHECK(doc["runs"][1]["clock"] == "fixed");
  }

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}

TEST_CASE("Genesis preserves scalar types, nested frame paths and exact numeric values",
          "[genesis_tracedesk]") {
  const auto tmp = make_temp_dir("exact_config");
  GenesisCompareOptions opts;
  opts.baseline_world_json = tmp / "world.json";
  {
    std::ofstream out(opts.baseline_world_json, std::ios::binary);
    REQUIRE(out.good());
    out << R"({"records":[
      {"revision":1,"status":"completed","design":true,"simulation":1.00000000000000001,
       "geometry":null,"parameters":1,"frame":{"origin":[0,1]},"outputs":{"x":1.00000000000000001}},
      {"revision":2,"status":"completed","design":"true","simulation":1.00000000000000002,
       "parameters":"1","frame":{"origin":[0,2]},"outputs":{"x":1.00000000000000002}}
    ]})";
  }
  std::string err;
  DiffReport rep;
  REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
  CHECK(rep.verdict == Verdict::NotComparable);
  CHECK(rep.metadata["genesis"]["confounded_params"] ==
        nlohmann::json::array({"design", "frame.origin.1", "geometry", "parameters", "simulation"}));
  opts.vary_params = {"design", "frame.origin", "geometry", "parameters", "simulation"};
  REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
  CHECK(rep.verdict == Verdict::Diff);
  REQUIRE(rep.first_output_diff.has_value());
  CHECK(rep.first_output_diff->field_path == "outputs.x");
  CHECK(rep.first_output_diff->abs_diff == "0.00000000000000001");

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}

TEST_CASE("Genesis scopes section names and axis aliases to their intended parameters", "[genesis_tracedesk]") {
  const auto tmp = make_temp_dir("selector");
  GenesisCompareOptions opts;
  opts.baseline_world_json = tmp / "world.json";
  DiffReport rep;
  std::string err;
  auto compare = [&](const nlohmann::json& before, const nlohmann::json& after, const char* selector) {
    auto a = before;
    auto b = after;
    a["revision"] = 1;
    b["revision"] = 2;
    a["status"] = b["status"] = "completed";
    write_json(opts.baseline_world_json, {{"records", nlohmann::json::array({a, b})}});
    opts.vary_params = {selector};
    return GenesisPlugin::CompareWorldRevisions(opts, rep, err);
  };
  REQUIRE(compare({{"backend", "cpu"}, {"geometry", {{"backend", "v1"}}}},
                  {{"backend", "cuda"}, {"geometry", {{"backend", "v2"}}}}, "backend"));
  CHECK(rep.verdict == Verdict::NotComparable);
  CHECK(rep.metadata["genesis"]["confounded_params"] == nlohmann::json::array({"geometry.backend"}));
  CHECK(rep.metadata["genesis"]["observed_varied_params"] == nlohmann::json::array({"backend"}));
  REQUIRE(compare({{"geometry", {{"backend", "v1"}}}}, {{"geometry", {{"backend", "v2"}}}}, "backend"));
  CHECK(rep.verdict == Verdict::Match);

  REQUIRE(compare({{"frame", {{"gain", {1, 2, 3}}}}}, {{"frame", {{"gain", {9, 2, 3}}}}}, "gain_x"));
  CHECK(rep.verdict == Verdict::Match);
  REQUIRE(compare({{"frame", {{"gain", {1, 2, 3, 4}}}}}, {{"frame", {{"gain", {9, 2, 3, 4}}}}}, "gain_x"));
  CHECK(rep.verdict == Verdict::NotComparable);
  REQUIRE(compare({{"frame", {{"gain", {{"0", 1}}}}}}, {{"frame", {{"gain", {{"0", 9}}}}}}, "gain_x"));
  CHECK(rep.verdict == Verdict::NotComparable);
  CHECK(rep.metadata["genesis"]["confounded_params"] == nlohmann::json::array({"frame.gain.0"}));

  const nlohmann::json object_shape{{"frame", {{"gain", {{"0", 1}, {"1", 2}, {"2", 3}}}}}};
  const nlohmann::json array_shape{{"frame", {{"gain", {1, 2, 3}}}}};
  REQUIRE(compare(object_shape, array_shape, "gain_x"));
  CHECK(rep.verdict == Verdict::NotComparable);
  CHECK(rep.metadata["genesis"]["confounded_params"] == nlohmann::json::array({"frame.gain"}));
  REQUIRE(compare(object_shape, array_shape, "frame.gain"));
  CHECK(rep.verdict == Verdict::Match);

  const nlohmann::json ambiguous{{"parameters", {{"a", {{"b", 1}}}, {"a.b", 2}}}};
  CHECK_FALSE(compare(ambiguous, ambiguous, "parameters"));
  CHECK(err.find("parameters.a.b") != std::string::npos);
  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}

TEST_CASE("Genesis compares populated trajectories and re-exports exact keyed frames", "[genesis_tracedesk]") {
  const auto tmp = make_temp_dir("trajectory");
  GenesisCompareOptions opts;
  opts.baseline_world_json = tmp / "world.json";
  {
    std::ofstream out(opts.baseline_world_json, std::ios::binary);
    REQUIRE(out.good());
    out << R"({"records":[
      {"revision":1,"status":"completed","snapshots":[],"trajectory":[
        {"t":1.00000000000000001,"x":1e-400},{"t":1.00000000000000002,"x":7}]},
      {"revision":2,"status":"completed","snapshots":[],"trajectory":[
        {"t":1.00000000000000002,"x":7},{"t":1.00000000000000001,"x":2e-400}]},
      {"revision":3,"status":"completed","snapshots":[],"trajectory":[false]}
    ]})";
  }
  DiffReport rep;
  std::string err;
  REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
  CHECK(rep.verdict == Verdict::Diff);
  CHECK(rep.aligned_record_count == 2);
  CHECK(rep.total_diff_records == 1);
  CHECK(rep.metadata["comparison_policy"]["key"] == "t");
  REQUIRE(rep.first_output_diff.has_value());
  CHECK(rep.first_output_diff->key == "1.00000000000000001");
  CHECK(rep.first_output_diff->field_path == "x");
  TraceDeskExportResult td;
  REQUIRE(TraceDeskExporter::Export(rep, tmp / "td", td, err));
  DiffReport reloaded;
  REQUIRE(ReadDiffReportJson(td.report_json_path, reloaded, err));
  REQUIRE(reloaded.records.size() == 2);
  CHECK(DumpExactJson(reloaded.records[0].baseline_json.at("x")) == "1e-400");
  CHECK(DumpExactJson(reloaded.records[0].candidate_json.at("x")) == "2e-400");
  CHECK(reloaded.metadata == rep.metadata);

  opts.candidate_revision = 3;
  CHECK_FALSE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
  CHECK(err.find("trajectory element #1") != std::string::npos);
  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}

TEST_CASE("GenesisPlugin generalizes to arbitrary non-plate mechanisms and declarative rules", "[genesis_tracedesk]") {
  const auto tmp = make_temp_dir("generic_mech");
  const auto world_path = tmp / "spring_damper_world.json";

  // Completely different mechanism schema (spring-damper, no part/hinge/pivot/omega!).
  const nlohmann::json world{
      {"records",
       nlohmann::json::array({
           {{"revision", 1},
            {"status", "completed"},
            {"backend", {{"name", "CustomPhysics"}, {"version", "1.0"}}},
            {"clock", {{"actual_step_us", 1000}}},
            {"design", {{"spring", {{"stiffness_n_m", 150.0}, {"damping_n_s_m", 2.0}}}}},
            {"trajectory",
             nlohmann::json::array({
                 {{"step", 1}, {"disp_m", 0.10}, {"work_j", 5.0}, {"ke_j", 2.0}, {"pe_j", 3.0}},
                 {{"step", 2}, {"disp_m", 0.08}, {"work_j", 5.0}, {"ke_j", 2.5}, {"pe_j", 2.5}}})}},
           {{"revision", 2},
            {"status", "completed"},
            {"backend", {{"name", "CustomPhysics"}, {"version", "1.0"}}},
            {"clock", {{"actual_step_us", 1000}}},
            {"design", {{"spring", {{"stiffness_n_m", 200.0}, {"damping_n_s_m", 2.0}}}}},
            {"trajectory",
             nlohmann::json::array({
                 {{"step", 1}, {"disp_m", 0.10}, {"work_j", 5.0}, {"ke_j", 2.0}, {"pe_j", 3.0}},
                 {{"step", 2}, {"disp_m", 0.06}, {"work_j", 5.0}, {"ke_j", 3.0}, {"pe_j", 2.5}}})}}, // ke+pe=5.5 != 5.0!
           {{"revision", 3},
            {"status", "failed"},
            {"backend", {{"name", "CustomPhysics"}, {"version", "1.0"}}},
            {"design", {{"spring", {{"stiffness_n_m", 200.0}, {"damping_n_s_m", 3.5}}}}},
            {"trajectory", nlohmann::json::array()}}})}};
  write_json(world_path, world);

  // 1. Isolated --vary stiffness_n_m without rules -> DIFF (exit 10)
  {
    GenesisCompareOptions opts;
    opts.baseline_world_json = world_path;
    opts.baseline_revision = 1;
    opts.candidate_revision = 2;
    opts.vary_params = {"stiffness_n_m"};

    DiffReport rep;
    std::string err;
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    CHECK(rep.exit_code == 10);
    CHECK(rep.metadata["genesis"]["backend"] == "CustomPhysics-1.0");
    CHECK(rep.metadata["genesis"]["candidate_clock"] == "step_1000us");
  }

  // 2. With conservation rule on work_j == ke_j + pe_j -> RULE_VIOLATION (exit 11)
  {
    GenesisCompareOptions opts;
    opts.baseline_world_json = world_path;
    opts.baseline_revision = 1;
    opts.candidate_revision = 2;
    opts.vary_params = {"stiffness_n_m"};

    std::string err;
    REQUIRE(LoadRulesFromJson(
        nlohmann::json::parse(R"([{"id":"work_energy","kind":"conservation","lhs":["work_j"],"rhs":["ke_j","pe_j"],"tol":"0.01"}])"),
        opts.extra_rules, err));

    DiffReport rep;
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::RuleViolation);
    CHECK(rep.exit_code == 11);
    REQUIRE(rep.violations.size() == 1);
    CHECK(rep.violations[0].side == "candidate");
  }

  // 3. Solver failed + confounded damping -> NOT_COMPARABLE (exit 12)
  {
    GenesisCompareOptions opts;
    opts.baseline_world_json = world_path;
    opts.baseline_revision = 1;
    opts.candidate_revision = 3;
    opts.vary_params = {"stiffness_n_m"};

    DiffReport rep;
    std::string err;
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK(rep.exit_code == 12);
  }

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}

TEST_CASE("TraceDeskExporter exports valid schema=1 Genesis/runs.json + report from any DiffReport", "[genesis_tracedesk]") {
  const auto tmp = make_temp_dir("tracedesk");

  GenesisCompareOptions opts;
  opts.baseline_world_json = plate_world_path();
  opts.baseline_revision = 1;
  opts.candidate_revision = 2;
  opts.vary_params = {"pivot_x_mm"};

  DiffReport rep;
  std::string err;
  REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));

  TraceDeskExportResult td_res;
  REQUIRE(TraceDeskExporter::Export(rep, tmp, td_res, err));
  REQUIRE(std::filesystem::exists(td_res.runs_json_path));
  REQUIRE(std::filesystem::exists(td_res.report_json_path));
  REQUIRE(std::filesystem::exists(td_res.report_html_path));

  std::ifstream in(td_res.runs_json_path, std::ios::binary);
  REQUIRE(in.good());
  const nlohmann::json runs_doc = nlohmann::json::parse(in);
  CHECK(runs_doc["schema"] == 1);
  CHECK(runs_doc["closed"] == true);
  REQUIRE(runs_doc["runs"].is_array());
  REQUIRE(runs_doc["runs"].size() == 2);
  CHECK(runs_doc["runs"][0]["loaded"].get<std::string>().size() == 64);
  CHECK(runs_doc["runs"][1]["loaded"].get<std::string>().size() == 64);
  CHECK(runs_doc["runs"][0]["issued"] == 81);
  CHECK(runs_doc["runs"][1]["step"].is_number_unsigned());

  // Long case_id (> 48 chars) must still produce DISTINCT baseline/candidate run IDs <= 48 chars.
  DiffReport long_rep = rep;
  long_rep.case_id = "very_long_experiment_identifier_that_exceeds_forty_eight_characters_total";
  const auto long_dir = tmp / "long_id";
  TraceDeskExportResult long_td;
  REQUIRE(TraceDeskExporter::Export(long_rep, long_dir, long_td, err));
  std::ifstream in_long(long_td.runs_json_path, std::ios::binary);
  const nlohmann::json long_doc = nlohmann::json::parse(in_long);
  const std::string id0 = long_doc["runs"][0]["id"].get<std::string>();
  const std::string id1 = long_doc["runs"][1]["id"].get<std::string>();
  CHECK(id0.size() <= 48);
  CHECK(id1.size() <= 48);
  CHECK(id0 != id1);

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}

TEST_CASE("GenesisPlugin handles empty snapshots, multi-underscore axis aliases, scalar type changes, and malformed status", "[genesis_tracedesk]") {
  const auto tmp = make_temp_dir("edge");
  const auto world_path = tmp / "edge_world.json";

  const nlohmann::json world{
      {"records",
       nlohmann::json::array({
           {{"revision", 1},
            {"status", "completed"},
            {"design", {{"hinge_pivot_mm", nlohmann::json::array({10, 20, 0})}, {"mode", "100"}}},
            {"snapshots", nlohmann::json::array({{{"time_us", 0}, {"v", 1.0}}})}},
           {{"revision", 2},
            {"status", "completed"},
            {"design", {{"hinge_pivot_mm", nlohmann::json::array({15, 20, 0})}, {"mode", "100"}}},
            {"snapshots", nlohmann::json::array({{{"time_us", 0}, {"v", 2.0}}})}},
           {{"revision", 3},
            {"status", "completed"},
            {"design", {{"hinge_pivot_mm", nlohmann::json::array({10, 20, 0})}, {"mode", 100}}},
            {"snapshots", nlohmann::json::array({{{"time_us", 0}, {"v", 1.0}}})}},
           {{"revision", 4},
            {"status", "completed"},
            {"design", {{"hinge_pivot_mm", nlohmann::json::array({10, 20, 0})}, {"mode", "100"}}},
            {"snapshots", nlohmann::json::array()}},
           {{"revision", 5},
            {"status", 123},
            {"design", {{"mode", "100"}}},
            {"snapshots", nlohmann::json::array()}}})}};
  write_json(world_path, world);

  std::string err;
  DiffReport rep;

  // 1. Multi-underscore 3D axis alias: hinge_pivot_mm.0 matches --vary hinge_pivot_x_mm
  {
    GenesisCompareOptions opts;
    opts.baseline_world_json = world_path;
    opts.baseline_revision = 1;
    opts.candidate_revision = 2;
    opts.vary_params = {"hinge_pivot_x_mm"};
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    CHECK(rep.metadata["genesis"]["confounded_params"].empty());
  }

  // 2. String "100" vs number 100 parameter type change detected as confounded!
  {
    GenesisCompareOptions opts;
    opts.baseline_world_json = world_path;
    opts.baseline_revision = 1;
    opts.candidate_revision = 3;
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK_FALSE(rep.metadata["genesis"]["confounded_params"].empty());
  }

  // 3. Explicit empty snapshots: [] yields 0 candidate records (NOT a synthetic 1-record summary)
  //    Because both revisions completed cleanly with identical parameters, dropped frames are a behavioral DIFF.
  {
    GenesisCompareOptions opts;
    opts.baseline_world_json = world_path;
    opts.baseline_revision = 1;
    opts.candidate_revision = 4;
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    CHECK(rep.candidate_record_count == 0);
    REQUIRE(rep.records.size() == 1);
    CHECK(rep.records[0].status == "missing_candidate");
  }

  // 4. Malformed non-string status returns false cleanly (no uncaught exception)
  {
    GenesisCompareOptions opts;
    opts.baseline_world_json = world_path;
    opts.baseline_revision = 1;
    opts.candidate_revision = 5;
    CHECK_FALSE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
  }

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}

TEST_CASE("Stage 2A P1: Genesis strict parsing, numeric --vary guard, metadata narrowing, string solver error, and TraceDesk truthfulness", "[genesis_tracedesk]") {
  const auto tmp = make_temp_dir("p1_gen_td");
  std::string err;

  // 1. Genesis rejects non-object snapshot elements and non-array snapshots/trajectory.
  {
    const auto bad_elem_path = tmp / "bad_elem.json";
    write_json(bad_elem_path, nlohmann::json{
        {"records", nlohmann::json::array({
            {{"revision", 1}, {"status", "completed"},
             {"snapshots", nlohmann::json::array({{{"time_us", 0}, {"v", 1.0}}})}},
            {{"revision", 2}, {"status", "completed"},
             {"snapshots", nlohmann::json::array({"CORRUPT", nullptr, 123})}},
            {{"revision", 3}, {"status", "completed"},
             {"snapshots", "not_an_array"}},
            {{"revision", 4}, {"status", "completed"},
             {"trajectory", 42}}})}});

    DiffReport rep;
    GenesisCompareOptions opts;
    opts.baseline_world_json = bad_elem_path;
    opts.baseline_revision = 1;

    opts.candidate_revision = 2;
    CHECK_FALSE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(err.find("must be a JSON object") != std::string::npos);

    opts.candidate_revision = 3;
    CHECK_FALSE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(err.find("snapshots") != std::string::npos);

    opts.candidate_revision = 4;
    CHECK_FALSE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(err.find("trajectory") != std::string::npos);
  }

  // 2. --vary 0 must NOT bypass confounding across array parameters; simulation.source and design.timestamp NOT suppressed;
  //    string-encoded solver error bound is enforced.
  {
    const auto p1_world = tmp / "p1_world.json";
    write_json(p1_world, nlohmann::json{
        {"records", nlohmann::json::array({
            {{"revision", 1}, {"status", "completed"},
             {"design", {{"hinge_pivot_mm", {10, 20, 0}}, {"other_vec", {1, 2, 3}}, {"timestamp", "2026-01-01"}}},
             {"simulation", {{"source", "model_A"}}},
             {"snapshots", nlohmann::json::array({{{"time_us", 0}, {"v", 1.0}}})}},
            {{"revision", 2}, {"status", "completed"},
             {"design", {{"hinge_pivot_mm", {15, 20, 0}}, {"other_vec", {9, 2, 3}}, {"timestamp", "2026-01-01"}}},
             {"simulation", {{"source", "model_A"}}},
             {"snapshots", nlohmann::json::array({{{"time_us", 0}, {"v", 2.0}}})}},
            {{"revision", 3}, {"status", "completed"},
             {"design", {{"hinge_pivot_mm", {10, 20, 0}}, {"other_vec", {1, 2, 3}}, {"timestamp", "2026-01-02"}}},
             {"simulation", {{"source", "model_B"}}},
             {"snapshots", nlohmann::json::array({{{"time_us", 0}, {"v", 1.0}}})}},
            {{"revision", 4}, {"status", "completed"},
             {"design", {{"hinge_pivot_mm", {10, 20, 0}}, {"other_vec", {1, 2, 3}}, {"timestamp", "2026-01-01"}}},
             {"simulation", {{"source", "model_A"}}},
             {"absolute_error_rad_s2", "0.05"},
             {"tolerance_rad_s2", "0.01"},
             {"snapshots", nlohmann::json::array({{{"time_us", 0}, {"v", 1.0}}})}}})}});

    DiffReport rep;
    GenesisCompareOptions opts;
    opts.baseline_world_json = p1_world;
    opts.baseline_revision = 1;

    // --vary 0 must NOT match hinge_pivot_mm.0 or other_vec.0
    opts.candidate_revision = 2;
    opts.vary_params = {"0"};
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK(rep.metadata["genesis"]["confounded_params"].size() == 2);

    // simulation.source and design.timestamp are NOT suppressed as metadata
    opts.candidate_revision = 3;
    opts.vary_params.clear();
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK(rep.metadata["genesis"]["confounded_params"].size() == 2);

    // String-encoded absolute_error_rad_s2 > tolerance_rad_s2 triggers RULE_VIOLATION (11)
    opts.candidate_revision = 4;
    opts.vary_params.clear();
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::RuleViolation);
    CHECK(rep.exit_code == 11);
    REQUIRE(rep.violations.size() == 1);
    CHECK(rep.violations[0].rule_id == "genesis_solver_error_bound");
  }

  // 3. TraceDeskExporter: truncated/NOT_COMPARABLE reports must emit complete=false and closed=false;
  //    baseline violations go on runs[0]["step"] (never runs[1]["step"]); missing digests fail closed!
  {
    const std::string valid_sha(64, 'a');

    // 3a. Truncated/NOT_COMPARABLE report -> complete=false, closed=false
    DiffReport nc_rep;
    nc_rep.mode = "diff";
    nc_rep.case_id = "trunc_case";
    nc_rep.verdict = Verdict::NotComparable;
    nc_rep.exit_code = 12;
    nc_rep.baseline_label = "b.jsonl";
    nc_rep.candidate_label = "c.jsonl";
    nc_rep.baseline_sha256 = valid_sha;
    nc_rep.candidate_sha256 = valid_sha;
    nc_rep.baseline_has_end_marker = true;
    nc_rep.candidate_has_end_marker = true;
    nc_rep.baseline_stream_complete = false;
    nc_rep.candidate_stream_complete = true;
    nc_rep.not_comparable_reasons = {"baseline end_marker count mismatch"};

    TraceDeskExportResult td_nc;
    REQUIRE(TraceDeskExporter::Export(nc_rep, tmp / "td_nc", td_nc, err));
    std::ifstream in_nc(td_nc.runs_json_path, std::ios::binary);
    const nlohmann::json nc_doc = nlohmann::json::parse(in_nc);
    CHECK(nc_doc["closed"] == false);
    CHECK(nc_doc["runs"][0]["complete"] == false);
    CHECK(nc_doc["runs"][1]["complete"] == false);

    // 3b. Baseline-only violation attributed strictly to base_run["step"], NOT cand_run["step"]!
    DiffReport bv_rep;
    bv_rep.mode = "diff";
    bv_rep.case_id = "base_viol";
    bv_rep.verdict = Verdict::RuleViolation;
    bv_rep.exit_code = 11;
    bv_rep.baseline_label = "b.jsonl";
    bv_rep.candidate_label = "c.jsonl";
    bv_rep.baseline_sha256 = valid_sha;
    bv_rep.candidate_sha256 = valid_sha;
    bv_rep.baseline_has_end_marker = true;
    bv_rep.candidate_has_end_marker = true;
    bv_rep.baseline_stream_complete = true;
    bv_rep.candidate_stream_complete = true;
    bv_rep.violations.push_back(RuleViolation{
        "baseline", "nn_rule", "non_negative", 3, 3, "#3", "x", "negative", "-1", ">= 0"});

    TraceDeskExportResult td_bv;
    REQUIRE(TraceDeskExporter::Export(bv_rep, tmp / "td_bv", td_bv, err));
    std::ifstream in_bv(td_bv.runs_json_path, std::ios::binary);
    const nlohmann::json bv_doc = nlohmann::json::parse(in_bv);
    CHECK(bv_doc["closed"] == true);
    CHECK(bv_doc["runs"][0]["step"] == 3);
    CHECK(bv_doc["runs"][1]["step"].is_null());

    // 3c. Missing/invalid SHA-256 fails closed (never silently fabricates hash).
    DiffReport no_sha_rep = bv_rep;
    no_sha_rep.baseline_sha256.clear();
    TraceDeskExportResult td_fail;
    CHECK_FALSE(TraceDeskExporter::Export(no_sha_rep, tmp / "td_fail", td_fail, err));
    CHECK(err.find("baseline_sha256") != std::string::npos);
  }

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}

TEST_CASE("Stage 2B coverage: Genesis --candidate-world, brep_valid=false, numeric solver error, single-shot world, and TraceDesk candidate violation", "[genesis_tracedesk]") {
  const auto tmp = make_temp_dir("stage2b_gen");
  std::string err;

  // 1. Separate --candidate-world JSON files (single-shot worlds without snapshots/trajectory)
  {
    const auto base_w = tmp / "base_single.json";
    const auto cand_w_match = tmp / "cand_single_match.json";
    const auto cand_w_diff = tmp / "cand_single_diff.json";
    write_json(base_w, nlohmann::json{
        {"records", nlohmann::json::array({
            {{"revision", 1}, {"status", "completed"},
             {"design", {{"mass_kg", 2.5}}},
             {"outputs", {{"peak_stress_mpa", 12.0}}}}})}});
    write_json(cand_w_match, nlohmann::json{
        {"records", nlohmann::json::array({
            {{"revision", 1}, {"status", "completed"},
             {"design", {{"mass_kg", 2.5}}},
             {"outputs", {{"peak_stress_mpa", 12.0}}}}})}});
    write_json(cand_w_diff, nlohmann::json{
        {"records", nlohmann::json::array({
            {{"revision", 1}, {"status", "completed"},
             {"design", {{"mass_kg", 2.5}}},
             {"outputs", {{"peak_stress_mpa", 15.5}}}}})}});

    GenesisCompareOptions opts;
    opts.baseline_world_json = base_w;
    opts.candidate_world_json = cand_w_match;
    opts.baseline_revision = 1;
    opts.candidate_revision = 1;

    DiffReport rep;
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::Match);
    CHECK(rep.aligned_record_count == 1);

    opts.candidate_world_json = cand_w_diff;
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    REQUIRE(rep.first_output_diff.has_value());
    CHECK(rep.first_output_diff->field_path == "outputs.peak_stress_mpa");
  }

  // 2. geometry.brep_valid == false -> NOT_COMPARABLE (12); numeric absolute_error_rad_s2 > tolerance_rad_s2 -> RULE_VIOLATION (11)
  {
    const auto geom_w = tmp / "geom_err.json";
    write_json(geom_w, nlohmann::json{
        {"records", nlohmann::json::array({
            {{"revision", 1}, {"status", "completed"},
             {"geometry", {{"brep_valid", true}}},
             {"snapshots", nlohmann::json::array({{{"time_us", 0}, {"v", 1.0}}})}},
            {{"revision", 2}, {"status", "completed"},
             {"geometry", {{"brep_valid", false}}},
             {"snapshots", nlohmann::json::array({{{"time_us", 0}, {"v", 1.0}}})}},
            {{"revision", 3}, {"status", "completed"},
             {"geometry", {{"brep_valid", true}}},
             {"absolute_error_rad_s2", 0.08},
             {"tolerance_rad_s2", 0.01},
             {"snapshots", nlohmann::json::array({{{"time_us", 0}, {"v", 1.0}}})}}})}});

    DiffReport rep;
    GenesisCompareOptions opts;
    opts.baseline_world_json = geom_w;
    opts.baseline_revision = 1;
    opts.candidate_revision = 2;
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK(rep.exit_code == 12);

    opts.candidate_revision = 3;
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::RuleViolation);
    CHECK(rep.exit_code == 11);
    REQUIRE(rep.violations.size() == 1);
    CHECK(rep.violations[0].side == "candidate");
    CHECK(rep.violations[0].rule_id == "genesis_solver_error_bound");

    // Export RULE_VIOLATION report with candidate-only revision-level violation to TraceDesk:
    // base_run["step"] is null, cand_run["step"] == 0, closed == true.
    TraceDeskExportResult td_res;
    REQUIRE(TraceDeskExporter::Export(rep, tmp / "td_cand_viol", td_res, err));
    std::ifstream ifs(td_res.runs_json_path, std::ios::binary);
    const nlohmann::json td_doc = nlohmann::json::parse(ifs);
    CHECK(td_doc["closed"] == true);
    CHECK(td_doc["runs"][0]["complete"] == true);
    CHECK(td_doc["runs"][1]["complete"] == true);
    CHECK(td_doc["runs"][0]["step"].is_null());
    CHECK(td_doc["runs"][1]["step"] == 0);
  }

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}
