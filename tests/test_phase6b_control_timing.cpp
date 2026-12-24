#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <string>

using namespace replaydelta::tests;

TEST_CASE("Phase 6B: Multirate control timing and independent work-energy residual audit counterexamples",
          "[phase6b]") {
  TempDir tmp("rd_p6b_timing_");

  // 1. Clean baseline: issued=16, effective=17, energy residual 0.00 <= 0.05 J -> exit 0!
  {
    const auto out = tmp.child("clean");
    const CliRunResult res = run_cli({
        "timing-audit",
        "--case", path_to_utf8(case_path("phase6_timing/timing_clean_step17/case.json")),
        "--out-dir", path_to_utf8(out)});
    INFO("stderr: " << res.stderr_text);
    REQUIRE(res.exit_code == 0);

    const auto j = read_json_file(out / "timing_report.json");
    REQUIRE(j["schema_version"] == "rd.timing.report.v1");
    REQUIRE(j["verdict"] == "CleanComparable");
    REQUIRE(j["inputs_comparable"] == true);
    REQUIRE(j["terminal_states_identical"] == true);
    REQUIRE(j["baseline_timing_all_ok"] == true);
    REQUIRE(j["candidate_timing_all_ok"] == true);
    REQUIRE(j["baseline_energy_ok"] == true);
    REQUIRE(j["candidate_energy_ok"] == true);
    REQUIRE(j["command_comparisons"].size() == 1);
    REQUIRE(j["command_comparisons"][0]["match_status"] == "Matched");
    REQUIRE(j["tracedesk_observations"].size() == 2);
  }

  // 2. Signature control-timing.md counterexample: early step=16, identical terminal state ("idle"),
  //    AND energy residual 0.01 <= 0.05 J -> MUST report TimingViolated (exit 14), never masked!
  {
    const auto out = tmp.child("early16");
    const CliRunResult res = run_cli({
        "timing-audit",
        "--case", path_to_utf8(case_path("phase6_timing/timing_early_step16_energy_ok/case.json")),
        "--out-dir", path_to_utf8(out)});
    REQUIRE(res.exit_code == 14);

    const auto j = read_json_file(out / "timing_report.json");
    REQUIRE(j["verdict"] == "TimingViolated");
    REQUIRE(j["terminal_states_identical"] == true);
    REQUIRE(j["candidate_energy_ok"] == true);
    REQUIRE(j["candidate_timing_all_ok"] == false);
    REQUIRE(j["command_comparisons"][0]["match_status"] == "EffectiveStepShifted");
    REQUIRE(j["command_comparisons"][0]["step_delta_candidate_minus_baseline"] == -1);
    bool saw_timing_viol = false;
    for (const auto& f : j["findings"]) {
      if (f["category"] == "TimingViolation" && f["side"] == "Candidate") {
        saw_timing_viol = true;
      }
    }
    REQUIRE(saw_timing_viol);
  }

  // 3. Converse counterexample: timing compliant (step=17), energy residual 0.30 > 0.05 J
  //    -> EnergyBalanceViolated (exit 14)!
  {
    const auto out = tmp.child("energy_fail");
    const CliRunResult res = run_cli({
        "timing-audit",
        "--case", path_to_utf8(case_path("phase6_timing/timing_ok_energy_exceeded/case.json")),
        "--out-dir", path_to_utf8(out)});
    REQUIRE(res.exit_code == 14);

    const auto j = read_json_file(out / "timing_report.json");
    REQUIRE(j["verdict"] == "EnergyBalanceViolated");
    REQUIRE(j["candidate_timing_all_ok"] == true);
    REQUIRE(j["candidate_energy_ok"] == false);
    REQUIRE(j["energy_evaluations"][1]["computed_residual"] == "0.3");
    REQUIRE(j["energy_evaluations"][1]["residual_within_budget"] == false);
  }

  // 4. Missing actuator observation (step=null) -> IncompleteEvidence (exit 12)!
  {
    const auto out = tmp.child("missing_obs");
    const CliRunResult res = run_cli({
        "timing-audit",
        "--case", path_to_utf8(case_path("phase6_timing/timing_missing_actuator_obs/case.json")),
        "--out-dir", path_to_utf8(out)});
    REQUIRE(res.exit_code == 12);

    const auto j = read_json_file(out / "timing_report.json");
    REQUIRE(j["verdict"] == "IncompleteEvidence");
    REQUIRE(j["command_comparisons"][0]["match_status"] == "MissingObservation");
    REQUIRE(j["tracedesk_observations"][1]["step"].is_null());
    REQUIRE(j["tracedesk_observations"][1]["complete"] == false);
  }

  // 5. Reordered external input + single-side early step (TraceDesk #19 / timing.md T4):
  //    suspends cross-version regression (exit 11) WHILE preserving single-side TimingViolation!
  {
    const auto out = tmp.child("reordered");
    const CliRunResult res = run_cli({
        "timing-audit",
        "--case", path_to_utf8(case_path("phase6_timing/timing_reordered_input_with_early_step/case.json")),
        "--out-dir", path_to_utf8(out)});
    REQUIRE(res.exit_code == 11);

    const auto j = read_json_file(out / "timing_report.json");
    REQUIRE(j["verdict"] == "SuspendedInputMismatch");
    REQUIRE(j["inputs_comparable"] == false);
    REQUIRE(j["candidate_timing_all_ok"] == false);
    bool saw_input = false;
    bool saw_single_side_timing = false;
    for (const auto& f : j["findings"]) {
      if (f["category"] == "ExternalInputMismatch") saw_input = true;
      if (f["category"] == "TimingViolation" && f["side"] == "Candidate") saw_single_side_timing = true;
    }
    REQUIRE(saw_input);
    REQUIRE(saw_single_side_timing);
  }
}

TEST_CASE("Phase 6B: Comparator matcher_key sensitivity, dual failure, and unit-mismatch preflight",
          "[phase6b]") {
  TempDir tmp("rd_p6b_edge_");

  // 1. matcher_key = "command+step" exposes comparator split on shifted step (timing.md T6).
  {
    const auto cdir = tmp.child("cmd_plus_step");
    std::filesystem::create_directories(cdir);
    auto cj = read_json_file(case_path("phase6_timing/timing_early_step16_energy_ok/case.json"));
    cj["matcher_key"] = "command+step";
    {
      std::ofstream ofs(cdir / "case.json", std::ios::binary);
      ofs << cj.dump(2) << "\n";
    }
    std::filesystem::copy_file(
        case_path("phase6_timing/timing_early_step16_energy_ok/baseline_trace.jsonl"),
        cdir / "baseline_trace.jsonl");
    std::filesystem::copy_file(
        case_path("phase6_timing/timing_early_step16_energy_ok/candidate_trace.jsonl"),
        cdir / "candidate_trace.jsonl");

    const auto out = tmp.child("cmd_plus_step_out");
    const CliRunResult res = run_cli({
        "timing-audit",
        "--case", path_to_utf8(cdir / "case.json"),
        "--out-dir", path_to_utf8(out)});
    REQUIRE(res.exit_code == 14);
    const auto rj = read_json_file(out / "timing_report.json");
    REQUIRE(rj["matcher_key"] == "command+step");
    REQUIRE(rj["command_comparisons"].size() == 2);
    bool saw_unmatched = false;
    bool saw_unexpected = false;
    for (const auto& c : rj["command_comparisons"]) {
      if (c["match_status"] == "UnmatchedExpectedUnderCommandPlusStep") saw_unmatched = true;
      if (c["match_status"] == "UnexpectedObservedUnderCommandPlusStep") saw_unexpected = true;
    }
    REQUIRE(saw_unmatched);
    REQUIRE(saw_unexpected);
    bool saw_key_warn = false;
    for (const auto& f : rj["findings"]) {
      if (f["category"] == "ComparatorKeySensitivity") saw_key_warn = true;
    }
    REQUIRE(saw_key_warn);
  }

  // 2. Unit mismatch (J vs kJ) MUST fail preflight with exit 2 (never implicitly convert units!).
  {
    const auto udir = tmp.child("unit_mismatch");
    std::filesystem::create_directories(udir);
    std::filesystem::copy_file(
        case_path("phase6_timing/timing_clean_step17/case.json"), udir / "case.json");
    std::filesystem::copy_file(
        case_path("phase6_timing/timing_clean_step17/baseline_trace.jsonl"),
        udir / "baseline_trace.jsonl");
    std::string ctext = read_text_file(
        case_path("phase6_timing/timing_clean_step17/candidate_trace.jsonl"));
    const size_t pos = ctext.find("\"unit\":\"J\"");
    REQUIRE(pos != std::string::npos);
    ctext.replace(pos, 10, "\"unit\":\"kJ\"");
    {
      std::ofstream ofs(udir / "candidate_trace.jsonl", std::ios::binary);
      ofs << ctext;
    }

    const CliRunResult res = run_cli({
        "timing-audit",
        "--case", path_to_utf8(udir / "case.json"),
        "--out-dir", path_to_utf8(tmp.child("unit_out"))});
    REQUIRE(res.exit_code == 2);
    REQUIRE(res.stderr_text.find("PhysicalUnitMismatch") != std::string::npos);
  }

  // 3. Regression (B1): Omitted command on Candidate MUST return IncompleteEvidence (exit 12), never exit 0!
  {
    const auto ddir = tmp.child("dropped_cmd");
    std::filesystem::create_directories(ddir);
    std::filesystem::copy_file(
        case_path("phase6_timing/timing_clean_step17/case.json"), ddir / "case.json");
    std::filesystem::copy_file(
        case_path("phase6_timing/timing_clean_step17/candidate_trace.jsonl"),
        ddir / "candidate_trace.jsonl");
    const std::string base_2cmds =
        R"({"record_type":"RunHeader","schema_version":"rd.timing.trace.v1","qualification_level":"LevelB_FullInitialRerun","run_id":"r4_base","build_id":"g1","loaded_artifact_sha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","rule_version":"delay-v1","input_id":"fixed-A","input_sha256":"1111111111111111111111111111111111111111111111111111111111111111","clock_id":"physics-250us","physics_step_us":250,"scan_period_steps":16,"expected_delay_steps":1,"initial_state_id":"hinge_rest_t0","terminal_state":"idle","external_commands":["drive/1/A"]})" "\n"
        R"({"record_type":"ControlCommandObservation","loop_id":"drive","scan_index":1,"command_id":"A","issued_step":16,"event_kind":"actuator.first-use","effective_step":17,"complete":true})" "\n"
        R"({"record_type":"ControlCommandObservation","loop_id":"drive","scan_index":2,"command_id":"B","issued_step":32,"event_kind":"actuator.first-use","effective_step":33,"complete":true})" "\n"
        R"({"record_type":"EnergyBalanceSample","window_end_step":32,"drive_work":"10.00","load_work":"8.50","delta_mech_energy":"1.50","load_work_target":"8.50","load_work_tol":"0.10","energy_residual_budget":"0.05","unit":"J"})" "\n"
        R"({"record_type":"CycleEndMarker","end_status":"Completed"})" "\n";
    {
      std::ofstream ofs(ddir / "baseline_trace.jsonl", std::ios::binary);
      ofs << base_2cmds;
    }

    const auto out = tmp.child("dropped_out");
    const CliRunResult res = run_cli({
        "timing-audit", "--case", path_to_utf8(ddir / "case.json"), "--out-dir", path_to_utf8(out)});
    REQUIRE(res.exit_code == 12);
    const auto rj = read_json_file(out / "timing_report.json");
    REQUIRE(rj["verdict"] == "IncompleteEvidence");
    REQUIRE(rj["candidate_timing_all_ok"] == false);
    // Multi-command baseline observations MUST have distinct disambiguated TraceDesk IDs (B3)!
    REQUIRE(rj["tracedesk_observations"][0]["id"] != rj["tracedesk_observations"][1]["id"]);
  }

  // 4. Regression (B2 & B3): Step overflow (> 2^53-1) and duplicate command keys MUST fail preflight (exit 2)!
  {
    const auto odir = tmp.child("step_overflow");
    std::filesystem::create_directories(odir);
    std::filesystem::copy_file(
        case_path("phase6_timing/timing_clean_step17/case.json"), odir / "case.json");
    std::filesystem::copy_file(
        case_path("phase6_timing/timing_clean_step17/baseline_trace.jsonl"),
        odir / "baseline_trace.jsonl");
    const std::string ovf_cand =
        R"({"record_type":"RunHeader","schema_version":"rd.timing.trace.v1","qualification_level":"LevelB_FullInitialRerun","run_id":"r_ovf","build_id":"g2","loaded_artifact_sha256":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb","rule_version":"delay-v1","input_id":"fixed-A","input_sha256":"1111111111111111111111111111111111111111111111111111111111111111","clock_id":"physics-250us","physics_step_us":250,"scan_period_steps":16,"expected_delay_steps":1,"initial_state_id":"hinge_rest_t0","terminal_state":"idle","external_commands":["drive/1/A"]})" "\n"
        R"({"record_type":"ControlCommandObservation","loop_id":"drive","scan_index":1,"command_id":"A","issued_step":9007199254740991,"event_kind":"actuator.first-use","effective_step":0,"complete":true})" "\n"
        R"({"record_type":"CycleEndMarker","end_status":"Completed"})" "\n";
    {
      std::ofstream ofs(odir / "candidate_trace.jsonl", std::ios::binary);
      ofs << ovf_cand;
    }
    REQUIRE(run_cli({"timing-audit", "--case", path_to_utf8(odir / "case.json"), "--out-dir", path_to_utf8(tmp.child("ovf_out"))})
                .exit_code == 2);

    const std::string dup_cand =
        R"({"record_type":"RunHeader","schema_version":"rd.timing.trace.v1","qualification_level":"LevelB_FullInitialRerun","run_id":"r_dup","build_id":"g2","loaded_artifact_sha256":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb","rule_version":"delay-v1","input_id":"fixed-A","input_sha256":"1111111111111111111111111111111111111111111111111111111111111111","clock_id":"physics-250us","physics_step_us":250,"scan_period_steps":16,"expected_delay_steps":1,"initial_state_id":"hinge_rest_t0","terminal_state":"idle","external_commands":["drive/1/A"]})" "\n"
        R"({"record_type":"ControlCommandObservation","loop_id":"drive","scan_index":1,"command_id":"A","issued_step":16,"event_kind":"actuator.first-use","effective_step":16,"complete":true})" "\n"
        R"({"record_type":"ControlCommandObservation","loop_id":"drive","scan_index":1,"command_id":"A","issued_step":16,"event_kind":"actuator.first-use","effective_step":17,"complete":true})" "\n"
        R"({"record_type":"CycleEndMarker","end_status":"Completed"})" "\n";
    {
      std::ofstream ofs(odir / "candidate_trace.jsonl", std::ios::binary);
      ofs << dup_cand;
    }
    REQUIRE(run_cli({"timing-audit", "--case", path_to_utf8(odir / "case.json"), "--out-dir", path_to_utf8(tmp.child("dup_out"))})
                .exit_code == 2);
  }
}
