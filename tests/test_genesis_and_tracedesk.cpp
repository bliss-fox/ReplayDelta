#include <catch_amalgamated.hpp>

#include "replaydelta/adapters/genesis/genesis_plugin.hpp"
#include "replaydelta/core/trace/rule_engine.hpp"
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
  {
    GenesisCompareOptions opts;
    opts.baseline_world_json = world_path;
    opts.baseline_revision = 1;
    opts.candidate_revision = 4;
    REQUIRE(GenesisPlugin::CompareWorldRevisions(opts, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK(rep.candidate_record_count == 0);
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
