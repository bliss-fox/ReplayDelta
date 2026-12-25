#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <string>

using namespace replaydelta::tests;

namespace {

// Mirrors TraceDesk/client/src/core/domain.ts:decode() exact schema & regex validation!
void assert_matches_tracedesk_client_decode_contract(const std::filesystem::path& runs_json_path,
                                                     const std::filesystem::path& matcher_json_path) {
  REQUIRE(std::filesystem::exists(runs_json_path));
  REQUIRE(std::filesystem::exists(matcher_json_path));
  const auto m = read_json_file(runs_json_path);
  const auto k = read_json_file(matcher_json_path);

  REQUIRE(m["schema"] == 1);
  REQUIRE(m["closed"] == true);
  REQUIRE(m["runs"].is_array());
  REQUIRE_FALSE(m["runs"].empty());

  REQUIRE(k["schema"] == 1);
  const std::string key = k["key"].get<std::string>();
  REQUIRE((key == "command" || key == "command+step"));

  const std::regex id_re("^[A-Za-z0-9_-]{1,48}$");
  const std::regex hex64_re("^[a-f0-9]{64}$");
  std::set<std::string> seen_ids;
  for (const auto& r : m["runs"]) {
    REQUIRE(r["id"].is_string());
    const std::string rid = r["id"].get<std::string>();
    REQUIRE(std::regex_match(rid, id_re));
    REQUIRE(seen_ids.insert(rid).second);
    REQUIRE(r["loaded"].is_string());
    REQUIRE(std::regex_match(r["loaded"].get<std::string>(), hex64_re));
    REQUIRE(r["rule"].is_string());
    REQUIRE_FALSE(r["rule"].get<std::string>().empty());
    REQUIRE(r["input"].is_string());
    REQUIRE_FALSE(r["input"].get<std::string>().empty());
    REQUIRE(r["clock"].is_string());
    REQUIRE_FALSE(r["clock"].get<std::string>().empty());
    REQUIRE(r["command"].is_string());
    REQUIRE_FALSE(r["command"].get<std::string>().empty());
    REQUIRE(r["kind"].is_string());
    REQUIRE_FALSE(r["kind"].get<std::string>().empty());
    REQUIRE(r["complete"].is_boolean());
    REQUIRE(r["issued"].is_number_integer());
    REQUIRE(r["issued"].get<int64_t>() >= 0);
    REQUIRE((r["step"].is_null() ||
             (r["step"].is_number_integer() && r["step"].get<int64_t>() >= 0)));
  }
}

} // namespace

TEST_CASE("Phase 6C: Timing audit -> EvidenceBundle -> TraceDesk Genesis/runs.json decode bridge & export-case",
          "[phase6c]") {
  TempDir tmp("rd_p6c_td_bridge_");

  // 1. Clean timing case -> bundle-pack -> advise -> human signoff -> tracedesk-export -> export-case.
  const auto tcase = case_path("phase6_timing/timing_clean_step17/case.json");
  const auto aud_dir = tmp.child("aud");
  REQUIRE(run_cli({"timing-audit", "--case", path_to_utf8(tcase), "--out-dir", path_to_utf8(aud_dir)})
              .exit_code == 0);

  const auto bundle_path = tmp.child("bundle.json");
  const CliRunResult pack = run_cli({
      "bundle-pack",
      "--case", path_to_utf8(tcase),
      "--report", path_to_utf8(aud_dir / "timing_report.json"),
      "--policy-id", "policy.timing.delay-v1",
      "--level", "LevelB",
      "--out", path_to_utf8(bundle_path)});
  INFO("pack stderr: " << pack.stderr_text);
  REQUIRE(pack.exit_code == 0);

  REQUIRE(run_cli({
              "bundle-signoff",
              "--bundle", path_to_utf8(bundle_path),
              "--signer-kind", "human_engineer",
              "--signer-id", "owner_eng",
              "--decision", "Approved",
              "--note", "Step 17 timing & energy verified",
              "--timestamp", "2026-12-24T12:00:00Z"})
              .exit_code == 0);

  const auto td_dir = tmp.child("tracedesk_out");
  const CliRunResult exp = run_cli({
      "tracedesk-export",
      "--bundle", path_to_utf8(bundle_path),
      "--case", path_to_utf8(tcase),
      "--report", path_to_utf8(aud_dir / "timing_report.json"),
      "--matcher-key", "command",
      "--out-dir", path_to_utf8(td_dir)});
  INFO("export stderr: " << exp.stderr_text);
  REQUIRE(exp.exit_code == 0);

  assert_matches_tracedesk_client_decode_contract(
      td_dir / "Genesis/runs.json", td_dir / "ReplayDelta/matcher.json");
  const auto runs_j = read_json_file(td_dir / "Genesis/runs.json");
  REQUIRE(runs_j["runs"].size() == 2);
  REQUIRE(runs_j["runs"][1]["id"] == "r4");
  REQUIRE(runs_j["runs"][1]["step"] == 17);
  REQUIRE(runs_j["runs"][1]["complete"] == true);

  const auto rev_j = read_json_file(td_dir / "reviews/review-1.json");
  REQUIRE(rev_j["status"] == "supported");
  REQUIRE(std::filesystem::exists(td_dir / "decisions/decision-1.json"));

  // Standalone case package for rd.timing.case.v1 must rerun cleanly!
  const auto pkg_dir = tmp.child("timing_pkg");
  REQUIRE(run_cli({
              "export-case",
              "--case", path_to_utf8(tcase),
              "--report-dir", path_to_utf8(aud_dir),
              "--bundle", path_to_utf8(bundle_path),
              "--out-dir", path_to_utf8(pkg_dir)})
              .exit_code == 0);
  REQUIRE(std::filesystem::exists(pkg_dir / "evidence/timing_report.json"));
  REQUIRE(read_text_file(pkg_dir / "RERUN.md").find("timing-audit --case case.json") != std::string::npos);
  REQUIRE(run_cli({
              "timing-audit",
              "--case", path_to_utf8(pkg_dir / "case.json"),
              "--out-dir", path_to_utf8(tmp.child("pkg_rerun"))})
              .exit_code == 0);

  // 2. Missing actuator observation (step=null) still exports valid TraceDesk client Genesis/runs.json
  //    with step=null & complete=false while review.status="unverified".
  {
    const auto mcase = case_path("phase6_timing/timing_missing_actuator_obs/case.json");
    const auto maud = tmp.child("maud");
    REQUIRE(run_cli({"timing-audit", "--case", path_to_utf8(mcase), "--out-dir", path_to_utf8(maud)})
                .exit_code == 12);
    const auto mbundle = tmp.child("mbundle.json");
    REQUIRE(run_cli({
                "bundle-pack",
                "--case", path_to_utf8(mcase),
                "--report", path_to_utf8(maud / "timing_report.json"),
                "--policy-id", "policy.timing.delay-v1",
                "--level", "LevelB",
                "--out", path_to_utf8(mbundle)})
                .exit_code == 0);
    const auto mtd = tmp.child("mtd");
    REQUIRE(run_cli({
                "tracedesk-export",
                "--bundle", path_to_utf8(mbundle),
                "--case", path_to_utf8(mcase),
                "--report", path_to_utf8(maud / "timing_report.json"),
                "--out-dir", path_to_utf8(mtd)})
                .exit_code == 0);
    assert_matches_tracedesk_client_decode_contract(
        mtd / "Genesis/runs.json", mtd / "ReplayDelta/matcher.json");
    const auto mr = read_json_file(mtd / "Genesis/runs.json");
    REQUIRE(mr["runs"][1]["step"].is_null());
    REQUIRE(mr["runs"][1]["complete"] == false);
    REQUIRE(read_json_file(mtd / "reviews/review-1.json")["status"] == "unverified");
  }

  // 3. Regression (M1): Observation with issued > Number.MAX_SAFE_INTEGER (2^53-1) MUST fail
  //    tracedesk-export preflight BEFORE writing any partial contract files!
  {
    const auto bad_rep_path = tmp.child("bad_safeint_report.json");
    auto rj = read_json_file(aud_dir / "timing_report.json");
    rj["tracedesk_observations"][0]["issued"] = 9007199254740992ULL;
    {
      std::ofstream ofs(bad_rep_path, std::ios::binary);
      ofs << rj.dump(2) << "\n";
    }
    const auto bad_bundle = tmp.child("bad_safeint_bundle.json");
    REQUIRE(run_cli({
                "bundle-pack",
                "--case", path_to_utf8(tcase),
                "--report", path_to_utf8(bad_rep_path),
                "--policy-id", "policy.timing.delay-v1",
                "--level", "LevelB",
                "--out", path_to_utf8(bad_bundle)})
                .exit_code == 0);
    const auto bad_td = tmp.child("bad_safeint_td");
    const CliRunResult bad_exp = run_cli({
        "tracedesk-export",
        "--bundle", path_to_utf8(bad_bundle),
        "--case", path_to_utf8(tcase),
        "--report", path_to_utf8(bad_rep_path),
        "--out-dir", path_to_utf8(bad_td)});
    REQUIRE(bad_exp.exit_code == 2);
    REQUIRE_FALSE(std::filesystem::exists(bad_td / "rounds/round-1/plan.json"));
    REQUIRE_FALSE(std::filesystem::exists(bad_td / "Genesis/runs.json"));
  }
}

TEST_CASE("Phase 6C: One-command genesis-pipeline orchestrates import, snapshot audit, bundle, TraceDesk, and case package",
          "[phase6c]") {
  TempDir tmp("rd_p6c_pipeline_");

  // 1. Clean 81-frame isolated pivot run -> exit 0 + full artifact graph!
  {
    const auto out = tmp.child("pipe_clean");
    const CliRunResult res = run_cli({
        "genesis-pipeline",
        "--world", path_to_utf8(case_path("phase4_interop/genesis_plate_pivot_isolated/genesis_world_run.json")),
        "--baseline-rev", "1",
        "--candidate-rev", "2",
        "--pinned", "mass_kg,density_kg_m3,thickness_mm,step_us,steps",
        "--expected-varied", "pivot_x_mm",
        "--include-snapshots",
        "--case-id", "plate_pipeline_81",
        "--advise-author", "ai-helper",
        "--advise-summary", "Pivot shift flips angular acceleration sign as expected",
        "--signoff-signer-kind", "human_engineer",
        "--signoff-signer-id", "owner_eng",
        "--signoff-decision", "Approved",
        "--signoff-note", "Verified 81-frame trajectory & tolerances",
        "--signoff-timestamp", "2026-12-24T12:10:00Z",
        "--export-case",
        "--out-dir", path_to_utf8(out)});
    INFO("pipeline stderr: " << res.stderr_text);
    REQUIRE(res.exit_code == 0);

    const auto sum = read_json_file(out / "pipeline_summary.json");
    REQUIRE(sum["schema_version"] == "rd.genesis.pipeline.v1");
    REQUIRE(sum["audit_verdict"] == "CleanComparable");
    REQUIRE(sum["final_exit_code"] == 0);
    REQUIRE(sum["snapshots_imported"]["baseline"] == 81);
    REQUIRE(sum["snapshots_imported"]["candidate"] == 81);
    REQUIRE(std::filesystem::exists(out / "tracedesk/decisions/decision-1.json"));
    REQUIRE(std::filesystem::exists(out / "case_package/package_manifest.json"));
    const auto rep = read_json_file(out / "audit/genesis_report.json");
    REQUIRE(rep["trajectory_summary"]["first_divergent_step"]["time_us"] == 250);
  }

  // 2. Confounded run (pivot + density) -> preserves exact exit 16 AND exports unverified review!
  {
    const auto out = tmp.child("pipe_confounded");
    const CliRunResult res = run_cli({
        "genesis-pipeline",
        "--world", path_to_utf8(case_path("phase4_interop/genesis_plate_pivot_density_confounded/genesis_world_run.json")),
        "--baseline-rev", "1",
        "--candidate-rev", "2",
        "--pinned", "mass_kg,density_kg_m3,thickness_mm,step_us,steps",
        "--expected-varied", "pivot_x_mm",
        "--include-snapshots",
        "--out-dir", path_to_utf8(out)});
    REQUIRE(res.exit_code == 16);
    const auto sum = read_json_file(out / "pipeline_summary.json");
    REQUIRE(sum["audit_verdict"] == "MultipleDeclaredVariablesChanged");
    REQUIRE(sum["final_exit_code"] == 16);
    REQUIRE(read_json_file(out / "tracedesk/reviews/review-1.json")["status"] == "unverified");
  }

  // 3. Non-human signoff in genesis-pipeline MUST be rejected (exit 2)!
  {
    const auto out = tmp.child("pipe_ai_signoff");
    const CliRunResult res = run_cli({
        "genesis-pipeline",
        "--world", path_to_utf8(case_path("phase4_interop/genesis_plate_pivot_isolated/genesis_world_run.json")),
        "--expected-varied", "pivot_x_mm",
        "--signoff-signer-kind", "ai_agent",
        "--signoff-signer-id", "bot",
        "--signoff-decision", "Approved",
        "--out-dir", path_to_utf8(out)});
    REQUIRE(res.exit_code == 2);
  }
}
