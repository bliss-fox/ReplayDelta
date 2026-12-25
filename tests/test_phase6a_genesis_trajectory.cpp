#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include "replaydelta/adapters/genesis/exact_decimal.hpp"
#include "replaydelta/adapters/genesis/genesis_trace_auditor.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace replaydelta::adapters::genesis;
using namespace replaydelta::tests;

namespace {

void write_lines(const std::filesystem::path& p, const std::vector<std::string>& lines) {
  std::filesystem::create_directories(p.parent_path());
  std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
  REQUIRE(ofs.is_open());
  for (const auto& l : lines) {
    ofs << l << "\n";
  }
  ofs.flush();
  REQUIRE(ofs.good());
}

std::vector<std::string> read_lines(const std::filesystem::path& p) {
  std::ifstream ifs(p, std::ios::binary);
  REQUIRE(ifs.is_open());
  std::vector<std::string> out;
  std::string line;
  while (std::getline(ifs, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty()) out.push_back(line);
  }
  return out;
}

} // namespace

TEST_CASE("Phase 6A: Overflow-free arbitrary-scale decimal arithmetic handles Chrono snapshot scales",
          "[phase6a]") {
  const auto sum = ExactDecimal::DecimalAdd("100.3", "-100.1");
  REQUIRE(sum.has_value());
  REQUIRE(*sum == "0.2");

  // Scale difference of 22 (would overflow int64 align_scales, must succeed cleanly here!)
  const auto diff = ExactDecimal::DecimalSubtract("0.010645099067139601", "-0.0000032819343065634514");
  REQUIRE(diff.has_value());
  REQUIRE(*diff == "0.0106483810014461644514");

  const auto zero = ExactDecimal::DecimalSubtract("-0.000", "0.0");
  REQUIRE(zero.has_value());
  REQUIRE(*zero == "0");

  const auto absd = ExactDecimal::DecimalAbsDiff("0.0000000000000000000001", "0.0000000000000000000005");
  REQUIRE(absd.has_value());
  REQUIRE(*absd == "0.0000000000000000000004");

  REQUIRE(ExactDecimal::DecimalCompare("0.010645099067139601", "-0.0000032819343065634514").value() == 1);
  REQUIRE(ExactDecimal::DecimalCompare("-0.0", "0").value() == 0);
  REQUIRE_FALSE(ExactDecimal::DecimalNormalize("NaN").has_value());
  REQUIRE_FALSE(ExactDecimal::DecimalNormalize("1e-5").has_value());

  const auto a = ExactDecimal::Parse("1.25");
  const auto b = ExactDecimal::Parse("2.75");
  REQUIRE(a.has_value());
  REQUIRE(b.has_value());
  const auto ab = ExactDecimal::Add(*a, *b);
  REQUIRE(ab.has_value());
  REQUIRE(ab->ToString() == "4");
}

TEST_CASE("Phase 6A: Authentic 81-frame Genesis plate snapshots import and pinpoint earliest divergence at t=250us",
          "[phase6a]") {
  TempDir tmp("rd_p6a_snaps_");
  const auto world_json = case_path("phase4_interop/genesis_plate_pivot_isolated/genesis_world_run.json");
  const auto imp_dir = tmp.child("imp");
  const auto aud_dir = tmp.child("aud");

  const CliRunResult imp = run_cli({
      "genesis-import",
      "--world", path_to_utf8(world_json),
      "--baseline-rev", "1",
      "--candidate-rev", "2",
      "--pinned", "mass_kg,density_kg_m3,thickness_mm,step_us,steps",
      "--expected-varied", "pivot_x_mm",
      "--include-snapshots",
      "--level", "LevelB",
      "--case-id", "plate_pivot_81frames",
      "--out-dir", path_to_utf8(imp_dir)});
  INFO("import stderr: " << imp.stderr_text);
  REQUIRE(imp.exit_code == 0);
  REQUIRE(imp.stdout_text.find("snapshots_b=81") != std::string::npos);
  REQUIRE(imp.stdout_text.find("snapshots_c=81") != std::string::npos);

  const CliRunResult aud = run_cli({
      "genesis-audit",
      "--case", path_to_utf8(imp_dir / "case.json"),
      "--out-dir", path_to_utf8(aud_dir)});
  INFO("audit stderr: " << aud.stderr_text);
  REQUIRE(aud.exit_code == 0);

  const auto rj = read_json_file(aud_dir / "genesis_report.json");
  REQUIRE(rj["verdict"] == "CleanComparable");
  // Raw snapshot observables MUST NOT fabricate synthetic Genesis tolerances!
  REQUIRE(rj["metric_comparisons"].size() == 1);
  REQUIRE(rj["metric_comparisons"][0]["metric_name"] == "initial_alpha_abs_error");

  const auto& ts = rj["trajectory_summary"];
  REQUIRE(ts["has_trajectory"] == true);
  REQUIRE(ts["total_steps_baseline"] == 81);
  REQUIRE(ts["total_steps_candidate"] == 81);
  REQUIRE(ts["common_steps_compared"] == 81);
  REQUIRE(ts["divergent_step_count"] == 80); // t=0 rest state matches; t=250..20000 diverge!
  REQUIRE(ts["first_divergent_step"].is_object());
  REQUIRE(ts["first_divergent_step"]["time_us"] == 250);
  REQUIRE(ts["first_divergent_step"]["diff_kind"] == "MetricValueDiff");
  REQUIRE(ts["first_divergent_step"]["baseline_locator"].get<std::string>().find("snapshots[1]") != std::string::npos);

  const std::string md = read_text_file(aud_dir / "genesis_report.md");
  REQUIRE(md.find("time_us=250 us") != std::string::npos);
}

TEST_CASE("Phase 6A: LevelC checkpoint-resume equivalence, drift localization, boundary mismatch, and truncation",
          "[phase6a]") {
  TempDir tmp("rd_p6a_levelc_");
  const auto world_json = case_path("phase4_interop/genesis_plate_pivot_isolated/genesis_world_run.json");

  // 0. Requesting formal LevelC on t=0 world_release WITHOUT --allow-synthetic-checkpoint-slice MUST be rejected (exit 2)!
  const CliRunResult formal_reject = run_cli({
      "genesis-import",
      "--world", path_to_utf8(world_json),
      "--baseline-rev", "1",
      "--candidate-rev", "1",
      "--pinned", "pivot_x_mm,mass_kg,density_kg_m3,thickness_mm,step_us,steps",
      "--level", "LevelC",
      "--include-snapshots",
      "--checkpoint-ref", "cp-plate-rev1-t5000",
      "--checkpoint-time-us", "5000",
      "--case-id", "plate_levelc_formal_reject",
      "--out-dir", path_to_utf8(tmp.child("formal_reject"))});
  REQUIRE(formal_reject.exit_code == 2);
  REQUIRE(formal_reject.stderr_text.find("QualificationLevelUnsupported") != std::string::npos);

  // 1. Explicit synthetic checkpoint slice demo on rev 1 vs rev 1 at t_cp=5000 us (81 full vs 61 resumed) -> exit 0!
  const auto clean_imp = tmp.child("clean_imp");
  const auto clean_aud = tmp.child("clean_aud");
  const CliRunResult imp = run_cli({
      "genesis-import",
      "--world", path_to_utf8(world_json),
      "--baseline-rev", "1",
      "--candidate-rev", "1",
      "--pinned", "pivot_x_mm,mass_kg,density_kg_m3,thickness_mm,step_us,steps",
      "--level", "LevelC",
      "--include-snapshots",
      "--allow-synthetic-checkpoint-slice",
      "--checkpoint-ref", "cp-plate-rev1-t5000",
      "--checkpoint-time-us", "5000",
      "--case-id", "plate_levelc_clean",
      "--out-dir", path_to_utf8(clean_imp)});
  INFO("levelc import stderr: " << imp.stderr_text);
  REQUIRE(imp.exit_code == 0);
  REQUIRE(imp.stdout_text.find("snapshots_b=81") != std::string::npos);
  REQUIRE(imp.stdout_text.find("snapshots_c=61") != std::string::npos);

  const CliRunResult aud = run_cli({
      "genesis-audit",
      "--case", path_to_utf8(clean_imp / "case.json"),
      "--out-dir", path_to_utf8(clean_aud)});
  INFO("levelc audit stderr: " << aud.stderr_text);
  REQUIRE(aud.exit_code == 0);

  const auto cj = read_json_file(clean_aud / "genesis_report.json");
  REQUIRE(cj["verdict"] == "CleanComparable");
  REQUIRE(cj["effective_qualification_level"] == "LevelC_CheckpointResume");
  REQUIRE(cj["synthetic_checkpoint_slice"] == true);

  // 1b. Synthetic slice report MUST be blocked from packing as a formal LevelC EvidenceBundle!
  const CliRunResult synth_pack = run_cli({
      "bundle-pack",
      "--case", path_to_utf8(clean_imp / "case.json"),
      "--report", path_to_utf8(clean_aud / "genesis_report.json"),
      "--policy-id", "policy.genesis.levelc",
      "--level", "LevelC",
      "--out", path_to_utf8(tmp.child("synth_bundle.json"))});
  REQUIRE(synth_pack.exit_code == 2);
  REQUIRE(synth_pack.stderr_text.find("SyntheticCheckpointSliceForbidden") != std::string::npos);
  REQUIRE(cj["trajectory_summary"]["has_checkpoint_boundary"] == true);
  REQUIRE(cj["trajectory_summary"]["checkpoint_time_us"] == 5000);
  REQUIRE(cj["trajectory_summary"]["checkpoint_boundary_matched"] == true);
  REQUIRE(cj["trajectory_summary"]["common_steps_compared"] == 61);
  REQUIRE(cj["trajectory_summary"]["divergent_step_count"] == 0);
  REQUIRE(cj["trajectory_summary"]["identical_prefix_chunks"] == cj["trajectory_summary"]["total_chunks"]);

  // 2. Post-checkpoint drift at t=10000 us (20 steps after checkpoint -> skips chunk 0 [16 steps]!) -> exit 14!
  {
    const auto drift_dir = tmp.child("drift_case");
    std::filesystem::create_directories(drift_dir);
    std::filesystem::copy_file(clean_imp / "case.json", drift_dir / "case.json");
    std::filesystem::copy_file(clean_imp / "baseline_trace.jsonl", drift_dir / "baseline_trace.jsonl");
    auto lines = read_lines(clean_imp / "candidate_trace.jsonl");
    bool mutated = false;
    for (auto& l : lines) {
      auto j = nlohmann::json::parse(l);
      if (j.value("record_type", "") == "TraceEvent" &&
          j.value("event_kind", "") == "PhysicsMetricSample" &&
          j.value("metric_name", "") == "omega_rad_s" &&
          j.contains("time_us") && j["time_us"] == 10000) {
        j["metric_value"] = "-1.500000";
        l = j.dump();
        mutated = true;
        break;
      }
    }
    REQUIRE(mutated);
    write_lines(drift_dir / "candidate_trace.jsonl", lines);

    const auto drift_aud = tmp.child("drift_aud");
    const CliRunResult res = run_cli({
        "genesis-audit",
        "--case", path_to_utf8(drift_dir / "case.json"),
        "--out-dir", path_to_utf8(drift_aud)});
    REQUIRE(res.exit_code == 14);
    const auto dj = read_json_file(drift_aud / "genesis_report.json");
    REQUIRE(dj["verdict"] == "PhysicsToleranceExceeded");
    REQUIRE(dj["trajectory_summary"]["checkpoint_boundary_matched"] == true);
    REQUIRE(dj["trajectory_summary"]["identical_prefix_chunks"] == 1); // First 16 steps identical!
    REQUIRE(dj["trajectory_summary"]["first_divergent_step"]["time_us"] == 10000);
    REQUIRE(dj["trajectory_summary"]["first_divergent_step"]["metric_name"] == "omega_rad_s");
  }

  // 3. Checkpoint boundary mismatch at t_cp=5000 us -> FixedConditionViolated (exit 16)!
  {
    const auto bmis_dir = tmp.child("bmis_case");
    std::filesystem::create_directories(bmis_dir);
    std::filesystem::copy_file(clean_imp / "case.json", bmis_dir / "case.json");
    std::filesystem::copy_file(clean_imp / "baseline_trace.jsonl", bmis_dir / "baseline_trace.jsonl");
    auto lines = read_lines(clean_imp / "candidate_trace.jsonl");
    bool mutated = false;
    for (auto& l : lines) {
      auto j = nlohmann::json::parse(l);
      if (j.value("record_type", "") == "TraceEvent" &&
          j.value("event_kind", "") == "PhysicsMetricSample" &&
          j.value("metric_name", "") == "omega_rad_s" &&
          j.contains("time_us") && j["time_us"] == 5000) {
        j["metric_value"] = "-9.999";
        l = j.dump();
        mutated = true;
        break;
      }
    }
    REQUIRE(mutated);
    write_lines(bmis_dir / "candidate_trace.jsonl", lines);

    const auto bmis_aud = tmp.child("bmis_aud");
    const CliRunResult res = run_cli({
        "genesis-audit",
        "--case", path_to_utf8(bmis_dir / "case.json"),
        "--out-dir", path_to_utf8(bmis_aud)});
    REQUIRE(res.exit_code == 16);
    const auto bj = read_json_file(bmis_aud / "genesis_report.json");
    REQUIRE(bj["verdict"] == "FixedConditionViolated");
    REQUIRE(bj["trajectory_summary"]["checkpoint_boundary_matched"] == false);
    REQUIRE(bj["trajectory_summary"]["first_divergent_step"]["diff_kind"] == "CheckpointBoundaryMismatch");
  }

  // 4. Truncated resumed suffix (drop final snapshot) -> IncompleteEvidence (exit 12)!
  {
    const auto trunc_dir = tmp.child("trunc_case");
    std::filesystem::create_directories(trunc_dir);
    std::filesystem::copy_file(clean_imp / "case.json", trunc_dir / "case.json");
    std::filesystem::copy_file(clean_imp / "baseline_trace.jsonl", trunc_dir / "baseline_trace.jsonl");
    auto lines = read_lines(clean_imp / "candidate_trace.jsonl");
    std::vector<std::string> trimmed;
    for (const auto& l : lines) {
      auto j = nlohmann::json::parse(l);
      if (j.contains("time_us") && j["time_us"] == 20000) {
        continue;
      }
      trimmed.push_back(l);
    }
    write_lines(trunc_dir / "candidate_trace.jsonl", trimmed);

    const auto trunc_aud = tmp.child("trunc_aud");
    const CliRunResult res = run_cli({
        "genesis-audit",
        "--case", path_to_utf8(trunc_dir / "case.json"),
        "--out-dir", path_to_utf8(trunc_aud)});
    REQUIRE(res.exit_code == 12);
    const auto tj = read_json_file(trunc_aud / "genesis_report.json");
    REQUIRE(tj["verdict"] == "IncompleteEvidence");
  }

  // 5. Mid-trajectory tolerance breach that later reconverges to 0 at final step -> STILL exit 14!
  {
    const auto mid_dir = tmp.child("mid_reconverge");
    std::filesystem::create_directories(mid_dir);
    const nlohmann::json case_j{
        {"schema_version", "rd.genesis.case.v1"},
        {"case_id", "mid_breach_reconverged"},
        {"required_qualification_level", "LevelB_FullInitialRerun"},
        {"baseline_trace_path", "base.jsonl"},
        {"candidate_trace_path", "cand.jsonl"},
        {"pinned_parameters", {"load_kg"}},
        {"expected_varied_parameter", ""}};
    write_lines(mid_dir / "case.json", {case_j.dump(2)});

    const std::string hdr_b =
        R"({"record_type":"RunHeader","schema_version":"rd.genesis.trace.v1","qualification_level":"LevelB_FullInitialRerun","run_label":"base","build_id":"g-v1","initial_state_id":"s0","drive_profile":"d0","solver_settings":"sol0","declared_parameters":{"load_kg":{"value":"2.0","unit":"kg"}}})";
    const std::string hdr_c =
        R"({"record_type":"RunHeader","schema_version":"rd.genesis.trace.v1","qualification_level":"LevelB_FullInitialRerun","run_label":"cand","build_id":"g-v2","initial_state_id":"s0","drive_profile":"d0","solver_settings":"sol0","declared_parameters":{"load_kg":{"value":"2.0","unit":"kg"}}})";
    write_lines(mid_dir / "base.jsonl", {
        hdr_b,
        R"({"record_type":"TraceEvent","step_pos":1,"time_us":250,"causal_key":{"session_id":"s","run_id":"b","revision":1,"generation":1},"event_kind":"PhysicsMetricSample","metric_name":"err_deg","metric_value":"0.01","metric_unit":"deg","target_value":"0","tolerance_abs":"0.05"})",
        R"({"record_type":"TraceEvent","step_pos":1,"time_us":250,"causal_key":{"session_id":"s","run_id":"b","revision":1,"generation":1},"event_kind":"StepEndMarker","end_status":"Completed"})",
        R"({"record_type":"TraceEvent","step_pos":2,"time_us":500,"causal_key":{"session_id":"s","run_id":"b","revision":1,"generation":1},"event_kind":"PhysicsMetricSample","metric_name":"err_deg","metric_value":"0.00","metric_unit":"deg","target_value":"0","tolerance_abs":"0.05"})",
        R"({"record_type":"TraceEvent","step_pos":2,"time_us":500,"causal_key":{"session_id":"s","run_id":"b","revision":1,"generation":1},"event_kind":"StepEndMarker","end_status":"Completed"})"});
    write_lines(mid_dir / "cand.jsonl", {
        hdr_c,
        R"({"record_type":"TraceEvent","step_pos":1,"time_us":250,"causal_key":{"session_id":"s","run_id":"c","revision":1,"generation":1},"event_kind":"PhysicsMetricSample","metric_name":"err_deg","metric_value":"0.25","metric_unit":"deg","target_value":"0","tolerance_abs":"0.05"})",
        R"({"record_type":"TraceEvent","step_pos":1,"time_us":250,"causal_key":{"session_id":"s","run_id":"c","revision":1,"generation":1},"event_kind":"StepEndMarker","end_status":"Completed"})",
        R"({"record_type":"TraceEvent","step_pos":2,"time_us":500,"causal_key":{"session_id":"s","run_id":"c","revision":1,"generation":1},"event_kind":"PhysicsMetricSample","metric_name":"err_deg","metric_value":"0.00","metric_unit":"deg","target_value":"0","tolerance_abs":"0.05"})",
        R"({"record_type":"TraceEvent","step_pos":2,"time_us":500,"causal_key":{"session_id":"s","run_id":"c","revision":1,"generation":1},"event_kind":"StepEndMarker","end_status":"Completed"})"});

    const auto mid_aud = tmp.child("mid_aud");
    const CliRunResult res = run_cli({
        "genesis-audit",
        "--case", path_to_utf8(mid_dir / "case.json"),
        "--out-dir", path_to_utf8(mid_aud)});
    REQUIRE(res.exit_code == 14);
    const auto mj = read_json_file(mid_aud / "genesis_report.json");
    REQUIRE(mj["verdict"] == "PhysicsToleranceExceeded");
    REQUIRE(mj["trajectory_summary"]["first_divergent_step"]["time_us"] == 250);
  }

  // 6. Regression (B4): Untimed Step 1 tolerance breach followed by timed Step 2 within tolerance
  //    MUST NOT be masked!
  {
    const auto mix_dir = tmp.child("mixed_untimed_timed");
    std::filesystem::create_directories(mix_dir);
    const nlohmann::json case_j{
        {"schema_version", "rd.genesis.case.v1"},
        {"case_id", "mixed_untimed_breach"},
        {"required_qualification_level", "LevelB_FullInitialRerun"},
        {"baseline_trace_path", "base.jsonl"},
        {"candidate_trace_path", "cand.jsonl"},
        {"pinned_parameters", {"load_kg"}},
        {"expected_varied_parameter", ""}};
    write_lines(mix_dir / "case.json", {case_j.dump(2)});
    const std::string hdr_b =
        R"({"record_type":"RunHeader","schema_version":"rd.genesis.trace.v1","qualification_level":"LevelB_FullInitialRerun","run_label":"base","build_id":"g-v1","initial_state_id":"s0","drive_profile":"d0","solver_settings":"sol0","declared_parameters":{"load_kg":{"value":"2.0","unit":"kg"}}})";
    const std::string hdr_c =
        R"({"record_type":"RunHeader","schema_version":"rd.genesis.trace.v1","qualification_level":"LevelB_FullInitialRerun","run_label":"cand","build_id":"g-v2","initial_state_id":"s0","drive_profile":"d0","solver_settings":"sol0","declared_parameters":{"load_kg":{"value":"2.0","unit":"kg"}}})";
    write_lines(mix_dir / "base.jsonl", {
        hdr_b,
        R"({"record_type":"TraceEvent","step_pos":1,"causal_key":{"session_id":"s","run_id":"b","revision":1,"generation":1},"event_kind":"PhysicsMetricSample","metric_name":"torque","metric_value":"0.1","metric_unit":"Nm","target_value":"0","tolerance_abs":"1.0"})",
        R"({"record_type":"TraceEvent","step_pos":1,"causal_key":{"session_id":"s","run_id":"b","revision":1,"generation":1},"event_kind":"StepEndMarker","end_status":"Completed"})",
        R"({"record_type":"TraceEvent","step_pos":2,"time_us":250,"causal_key":{"session_id":"s","run_id":"b","revision":1,"generation":1},"event_kind":"PhysicsMetricSample","metric_name":"torque","metric_value":"0.1","metric_unit":"Nm","target_value":"0","tolerance_abs":"1.0"})",
        R"({"record_type":"TraceEvent","step_pos":2,"time_us":250,"causal_key":{"session_id":"s","run_id":"b","revision":1,"generation":1},"event_kind":"StepEndMarker","end_status":"Completed"})"});
    write_lines(mix_dir / "cand.jsonl", {
        hdr_c,
        R"({"record_type":"TraceEvent","step_pos":1,"causal_key":{"session_id":"s","run_id":"c","revision":1,"generation":1},"event_kind":"PhysicsMetricSample","metric_name":"torque","metric_value":"5.0","metric_unit":"Nm","target_value":"0","tolerance_abs":"1.0"})",
        R"({"record_type":"TraceEvent","step_pos":1,"causal_key":{"session_id":"s","run_id":"c","revision":1,"generation":1},"event_kind":"StepEndMarker","end_status":"Completed"})",
        R"({"record_type":"TraceEvent","step_pos":2,"time_us":250,"causal_key":{"session_id":"s","run_id":"c","revision":1,"generation":1},"event_kind":"PhysicsMetricSample","metric_name":"torque","metric_value":"0.1","metric_unit":"Nm","target_value":"0","tolerance_abs":"1.0"})",
        R"({"record_type":"TraceEvent","step_pos":2,"time_us":250,"causal_key":{"session_id":"s","run_id":"c","revision":1,"generation":1},"event_kind":"StepEndMarker","end_status":"Completed"})"});

    const auto mix_aud = tmp.child("mix_aud");
    REQUIRE(run_cli({"genesis-audit", "--case", path_to_utf8(mix_dir / "case.json"), "--out-dir", path_to_utf8(mix_aud)})
                .exit_code == 14);
    REQUIRE(read_json_file(mix_aud / "genesis_report.json")["verdict"] == "PhysicsToleranceExceeded");
  }

  // 7. Regression (B5): LevelC trajectory without checkpoint_time_us fails preflight (exit 2),
  //    and boundary MetricPresenceDiff sets checkpoint_boundary_matched=false!
  {
    const auto nocp_dir = tmp.child("levelc_no_cptime");
    std::filesystem::create_directories(nocp_dir);
    std::filesystem::copy_file(clean_imp / "case.json", nocp_dir / "case.json");
    std::filesystem::copy_file(clean_imp / "baseline_trace.jsonl", nocp_dir / "baseline_trace.jsonl");
    auto lines = read_lines(clean_imp / "candidate_trace.jsonl");
    auto hdr = nlohmann::json::parse(lines[0]);
    hdr.erase("checkpoint_time_us");
    lines[0] = hdr.dump();
    write_lines(nocp_dir / "candidate_trace.jsonl", lines);

    const CliRunResult res = run_cli({
        "genesis-audit",
        "--case", path_to_utf8(nocp_dir / "case.json"),
        "--out-dir", path_to_utf8(tmp.child("nocp_aud"))});
    REQUIRE(res.exit_code == 2);
    REQUIRE(res.stderr_text.find("QualificationCredentialMissing") != std::string::npos);
  }

  // 8. Regression (M2): LevelC import with candidate world JSON missing "snapshots" array fails exit 2!
  {
    auto wj = read_json_file(world_json);
    wj["records"][0].erase("snapshots");
    const auto bad_world = tmp.child("cand_no_snaps.json");
    write_lines(bad_world, {wj.dump()});

    const CliRunResult res = run_cli({
        "genesis-import",
        "--baseline-world", path_to_utf8(world_json),
        "--candidate-world", path_to_utf8(bad_world),
        "--baseline-rev", "1",
        "--candidate-rev", "1",
        "--level", "LevelC",
        "--include-snapshots",
        "--checkpoint-ref", "cp-1",
        "--checkpoint-time-us", "5000",
        "--out-dir", path_to_utf8(tmp.child("bad_levelc_imp"))});
    REQUIRE(res.exit_code == 2);
  }
}
