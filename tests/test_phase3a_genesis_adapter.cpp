#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include "replaydelta/adapters/genesis/exact_decimal.hpp"
#include "replaydelta/adapters/genesis/genesis_trace_auditor.hpp"

#include <string>

using namespace replaydelta::adapters::genesis;
using namespace replaydelta::tests;

TEST_CASE("Phase 3A: ExactDecimal avoids IEEE-754 floating-point drift on tolerance boundaries",
          "[phase3a]") {
  // Classic float trap: 0.3 - 0.1 == 0.19999999999999998 in double, or 0.3 - 0.2 == 0.09999999999999998,
  // and 100.3 - 100.1 == 0.20000000000000284 > 0.2 in IEEE-754 double!
  const auto a = ExactDecimal::Parse("100.3");
  const auto b = ExactDecimal::Parse("100.1");
  const auto tol = ExactDecimal::Parse("0.200");
  REQUIRE(a.has_value());
  REQUIRE(b.has_value());
  REQUIRE(tol.has_value());

  const auto diff = ExactDecimal::AbsDiff(*a, *b);
  REQUIRE(diff.has_value());
  REQUIRE(diff->ToString() == "0.2");
  const auto cmp = ExactDecimal::Compare(*diff, *tol);
  REQUIRE(cmp.has_value());
  REQUIRE(*cmp == 0); // Strictly <= 0.200 with zero float drift!

  // Reject malformed non-decimal inputs cleanly.
  REQUIRE_FALSE(ExactDecimal::Parse("").has_value());
  REQUIRE_FALSE(ExactDecimal::Parse("NaN").has_value());
  REQUIRE_FALSE(ExactDecimal::Parse("1.2.3").has_value());
  REQUIRE_FALSE(ExactDecimal::Parse("1e-5").has_value());
  REQUIRE_FALSE(ExactDecimal::Parse("-").has_value());
  REQUIRE_FALSE(ExactDecimal::Parse("99999999999999999999").has_value()); // int64 overflow rejected

  // Negative numbers, trailing fractional zeros, sign-flipping AbsDiff, and high-scale Compare (PoC7).
  const auto trailing = ExactDecimal::Parse("1.0000000000000000000");
  REQUIRE(trailing.has_value());
  REQUIRE(trailing->ToString() == "1");

  const auto neg_a = ExactDecimal::Parse("-2.75");
  const auto pos_b = ExactDecimal::Parse("1.25");
  REQUIRE(neg_a.has_value());
  REQUIRE(pos_b.has_value());
  REQUIRE(ExactDecimal::Compare(*neg_a, *pos_b).value() == -1);
  const auto abs_ab = ExactDecimal::AbsDiff(*neg_a, *pos_b);
  REQUIRE(abs_ab.has_value());
  REQUIRE(abs_ab->ToString() == "4");

  const auto tiny = ExactDecimal::Parse("0.0000000000000000001"); // 1e-19
  const auto big_tol = ExactDecimal::Parse("10");
  REQUIRE(tiny.has_value());
  REQUIRE(big_tol.has_value());
  const auto cmp_tiny_tol = ExactDecimal::Compare(*tiny, *big_tol);
  REQUIRE(cmp_tiny_tol.has_value());
  REQUIRE(*cmp_tiny_tol == -1); // 1e-19 < 10 with zero int64 alignment overflow!
}

TEST_CASE("Phase 3A: Genesis 4D discrete trace classification via CLI (discard vs stale writeback vs unknown)",
          "[phase3a]") {
  TempDir tmp("rd_p3a_discrete_");

  // 1. Late async result after cancel cleanly discarded -> CleanComparable (exit 0).
  {
    const auto out_dir = tmp.child("discard");
    const auto cfile = case_path("phase3_protocols/genesis_cancel_discard/case.json");
    const CliRunResult res = run_cli({"genesis-audit", "--case", cfile.string(), "--out-dir", out_dir.string()});
    INFO("stderr: " << res.stderr_text);
    REQUIRE(res.exit_code == 0);
    const auto j = read_json_file(out_dir / "genesis_report.json");
    REQUIRE(j["verdict"] == "CleanComparable");
    REQUIRE(j["effective_qualification_level"] == "LevelA_ReadOnlyTraceAudit");
    REQUIRE(j["baseline_late_discarded_count"] == 1);
    REQUIRE(j["candidate_late_discarded_count"] == 1);
  }

  // 2. Cancelled stale generation=1 illegally writes back -> StaleWritebackViolated (exit 14).
  {
    const auto out_dir = tmp.child("stale_wb");
    const auto cfile = case_path("phase3_protocols/genesis_stale_writeback/case.json");
    const CliRunResult res = run_cli({"genesis-audit", "--case", cfile.string(), "--out-dir", out_dir.string()});
    INFO("stderr: " << res.stderr_text);
    REQUIRE(res.exit_code == 14);
    const auto j = read_json_file(out_dir / "genesis_report.json");
    REQUIRE(j["verdict"] == "StaleWritebackViolated");
    bool saw_stale_viol = false;
    for (const auto& f : j["findings"]) {
      if (f["category"] == "StaleGenerationWritebackViolation" &&
          f["causal_key"]["generation"] == 1) {
        saw_stale_viol = true;
      }
    }
    REQUIRE(saw_stale_viol);
  }

  // 3. Missing StepEndMarker + missing pinned load_mass -> IncompleteEvidence (exit 12).
  {
    const auto out_dir = tmp.child("missing");
    const auto cfile = case_path("phase3_protocols/genesis_missing_evidence/case.json");
    const CliRunResult res = run_cli({"genesis-audit", "--case", cfile.string(), "--out-dir", out_dir.string()});
    INFO("stderr: " << res.stderr_text);
    REQUIRE(res.exit_code == 12);
    const auto j = read_json_file(out_dir / "genesis_report.json");
    REQUIRE(j["verdict"] == "IncompleteEvidence");
    REQUIRE(j["missing_pinned_parameters"].size() == 1);
    REQUIRE(j["missing_pinned_parameters"][0] == "load_mass");
  }
}

TEST_CASE("Phase 3A: Pivot-move vs load-reduction causal isolation and unit/qualification strictness",
          "[phase3a]") {
  TempDir tmp("rd_p3a_joint_");

  // 1. Both pivot_pos and load_mass changed -> MultipleDeclaredVariablesChanged (exit 16).
  {
    const auto out_dir = tmp.child("confounded");
    const auto cfile = case_path("phase3_protocols/genesis_pivot_load_confounded/case.json");
    const CliRunResult res = run_cli({"genesis-audit", "--case", cfile.string(), "--out-dir", out_dir.string()});
    INFO("stderr: " << res.stderr_text);
    REQUIRE(res.exit_code == 16);
    const auto j = read_json_file(out_dir / "genesis_report.json");
    REQUIRE(j["verdict"] == "MultipleDeclaredVariablesChanged");
    REQUIRE(j["actual_varied_parameters"].size() == 2);
    const std::string rec = j["recommended_next_experiment"].get<std::string>();
    REQUIRE(rec.find("OldPivot+OldLoad") != std::string::npos);
    REQUIRE(rec.find("NewPivot+OldLoad") != std::string::npos);
  }

  // 2. Fixed load_mass=12.500 kg, only pivot_pos varied -> CleanComparable (exit 0) + LevelB preserved!
  {
    const auto out_dir = tmp.child("isolated");
    const auto cfile = case_path("phase3_protocols/genesis_pivot_load_isolated/case.json");
    const CliRunResult res = run_cli({"genesis-audit", "--case", cfile.string(), "--out-dir", out_dir.string()});
    INFO("stderr: " << res.stderr_text);
    REQUIRE(res.exit_code == 0);
    const auto j = read_json_file(out_dir / "genesis_report.json");
    const std::string md = read_text_file(out_dir / "genesis_report.md");
    REQUIRE(j["verdict"] == "CleanComparable");
    REQUIRE(j["effective_qualification_level"] == "LevelB_FullInitialRerun");
    REQUIRE(j["actual_varied_parameters"].size() == 1);
    REQUIRE(j["actual_varied_parameters"][0] == "pivot_pos");
    REQUIRE(j["metric_comparisons"].size() == 1);
    REQUIRE(j["metric_comparisons"][0]["delta_candidate_minus_baseline"] == "-11.3");
    REQUIRE(j["metric_comparisons"][0]["baseline_within_tolerance"] == false); // |165.4 - 150| = 15.4 > 10
    REQUIRE(j["metric_comparisons"][0]["candidate_within_tolerance"] == true); // |154.1 - 150| = 4.1 <= 10
    REQUIRE(md.find("物理模型、单位与容差定义及物理达标签署权严格归属 Genesis") != std::string::npos);
  }

  // 3. Unit mismatch (kg vs g) MUST fail preflight cleanly (no implicit unit conversion!).
  {
    GenesisAuditCase c;
    c.schema_version = std::string(kGenesisCaseSchemaVersion);
    c.case_id = "unit_mismatch_test";
    c.required_qualification_level = QualificationLevel::LevelA_ReadOnlyTraceAudit;
    c.pinned_parameters = {"load_mass"};

    GenesisTrace b, cand;
    b.header.qualification_level = QualificationLevel::LevelA_ReadOnlyTraceAudit;
    b.header.declared_parameters["load_mass"] = GenesisMeasuredQuantity{"12.500", "kg"};
    cand.header.qualification_level = QualificationLevel::LevelA_ReadOnlyTraceAudit;
    cand.header.declared_parameters["load_mass"] = GenesisMeasuredQuantity{"12500", "g"};

    GenesisAuditReport rep;
    std::string err;
    REQUIRE_FALSE(GenesisTraceAuditor::AuditJointControlExperiment(c, b, cand, rep, err));
    REQUIRE(err.find("PhysicalUnitMismatch") != std::string::npos);
    REQUIRE(rep.exit_code == 2);
  }

  // 4. LevelA trace CANNOT satisfy a LevelC_CheckpointResume requirement!
  {
    GenesisAuditCase c;
    c.schema_version = std::string(kGenesisCaseSchemaVersion);
    c.case_id = "level_upgrade_forbid";
    c.required_qualification_level = QualificationLevel::LevelC_CheckpointResume;

    GenesisTrace b, cand;
    b.header.qualification_level = QualificationLevel::LevelA_ReadOnlyTraceAudit;
    cand.header.qualification_level = QualificationLevel::LevelC_CheckpointResume;
    cand.header.initial_state_id = "pose_01";
    cand.header.drive_profile = "ramp_50hz";
    cand.header.solver_settings = "rk4_dt1ms";
    cand.header.checkpoint_ref = "ckpt_sha256_abc";

    GenesisAuditReport rep;
    std::string err;
    REQUIRE_FALSE(GenesisTraceAuditor::AuditJointControlExperiment(c, b, cand, rep, err));
    REQUIRE(err.find("QualificationLevelInsufficient") != std::string::npos);
    REQUIRE(rep.exit_code == 2);
  }
}

TEST_CASE("Phase 3A: Strict guards against qualification inflation, fixed-condition tampering, missing metrics, and scale-mismatch comparison",
          "[phase3a]") {
  auto make_valid_step_trace = [](QualificationLevel ql,
                                  const std::string& init_state,
                                  const std::string& drive,
                                  const std::string& solver,
                                  const std::string& ckpt,
                                  const std::string& pivot_val,
                                  const std::string& load_val,
                                  bool include_metric,
                                  const std::string& metric_val = "0.0000000000000000001",
                                  const std::string& target = "0",
                                  const std::string& tol = "10") {
    GenesisTrace t;
    t.header.schema_version = std::string(kGenesisTraceSchemaVersion);
    t.header.qualification_level = ql;
    t.header.run_label = "run";
    t.header.build_id = "genesis-test-build";
    t.header.initial_state_id = init_state;
    t.header.drive_profile = drive;
    t.header.solver_settings = solver;
    t.header.checkpoint_ref = ckpt;
    t.header.declared_parameters["pivot_pos"] = GenesisMeasuredQuantity{pivot_val, "mm"};
    t.header.declared_parameters["load_mass"] = GenesisMeasuredQuantity{load_val, "kg"};

    if (include_metric) {
      GenesisTraceEvent me;
      me.step_pos = 1;
      me.causal_key = GenesisCausalKey{"S1", "R1", 1, 1};
      me.event_kind = GenesisEventKind::PhysicsMetricSample;
      me.metric_name = "tip_err";
      me.metric_value = metric_val;
      me.metric_unit = "mm";
      me.target_value = target;
      me.tolerance_abs = tol;
      me.raw_locator = "trace#1";
      t.events.push_back(me);
    }
    GenesisTraceEvent end;
    end.step_pos = 1;
    end.causal_key = GenesisCausalKey{"S1", "R1", 1, 1};
    end.event_kind = GenesisEventKind::StepEndMarker;
    end.end_status = GenesisEndStatus::Completed;
    end.raw_locator = "trace#2";
    t.events.push_back(end);
    return t;
  };

  // PoC1: Claiming LevelC without initial_state/drive/solver or checkpoint_ref MUST fail preflight (exit 2).
  {
    GenesisAuditCase c;
    c.schema_version = std::string(kGenesisCaseSchemaVersion);
    c.case_id = "poc1_levelc_no_creds";
    c.required_qualification_level = QualificationLevel::LevelC_CheckpointResume;
    c.pinned_parameters = {"load_mass", "pivot_pos"};

    const auto b = make_valid_step_trace(
        QualificationLevel::LevelC_CheckpointResume, "", "", "", "", "120.0", "12.500", true);
    const auto cand = make_valid_step_trace(
        QualificationLevel::LevelC_CheckpointResume, "", "", "", "", "120.0", "12.500", true);
    GenesisAuditReport rep;
    std::string err;
    REQUIRE_FALSE(GenesisTraceAuditor::AuditJointControlExperiment(c, b, cand, rep, err));
    REQUIRE(err.find("QualificationCredentialMissing") != std::string::npos);
    REQUIRE(rep.exit_code == 2);

    // LevelC with initial state creds but missing checkpoint_ref STILL rejected!
    const auto b2 = make_valid_step_trace(
        QualificationLevel::LevelC_CheckpointResume, "pose_A", "ramp", "rk4", "", "120.0", "12.500", true);
    const auto cand2 = make_valid_step_trace(
        QualificationLevel::LevelC_CheckpointResume, "pose_A", "ramp", "rk4", "", "120.0", "12.500", true);
    REQUIRE_FALSE(GenesisTraceAuditor::AuditJointControlExperiment(c, b2, cand2, rep, err));
    REQUIRE(err.find("checkpoint_ref") != std::string::npos);
    REQUIRE(rep.exit_code == 2);

    // LevelC WITH full credentials succeeds cleanly (also verifies PoC7: 1e-19 <= 10 passes without overflow!).
    const auto b3 = make_valid_step_trace(
        QualificationLevel::LevelC_CheckpointResume, "pose_A", "ramp", "rk4", "ckpt_01", "120.0", "12.500", true);
    const auto cand3 = make_valid_step_trace(
        QualificationLevel::LevelC_CheckpointResume, "pose_A", "ramp", "rk4", "ckpt_01", "120.0", "12.500", true);
    REQUIRE(GenesisTraceAuditor::AuditJointControlExperiment(c, b3, cand3, rep, err));
    REQUIRE(rep.verdict == GenesisAuditVerdict::CleanComparable);
    REQUIRE(rep.exit_code == 0);
    REQUIRE(rep.metric_comparisons.size() == 1);
    REQUIRE(rep.metric_comparisons[0].candidate_within_tolerance);
  }

  // PoC3: Tampering pinned load_mass alone AND/OR RunHeader fixed conditions MUST NOT pass as CleanComparable!
  {
    GenesisAuditCase c;
    c.schema_version = std::string(kGenesisCaseSchemaVersion);
    c.case_id = "poc3_pinned_and_header_viol";
    c.required_qualification_level = QualificationLevel::LevelB_FullInitialRerun;
    c.pinned_parameters = {"load_mass"};
    c.expected_varied_parameter = "pivot_pos";

    const auto b = make_valid_step_trace(
        QualificationLevel::LevelB_FullInitialRerun, "pose_A", "ramp_50hz", "rk4_dt1ms", "",
        "120.0", "12.500", true);
    // Candidate leaves pivot_pos untouched, mutates pinned load_mass AND RunHeader conditions!
    const auto cand = make_valid_step_trace(
        QualificationLevel::LevelB_FullInitialRerun, "pose_B", "step_100hz", "euler_dt10ms", "",
        "120.0", "8.000", true);
    GenesisAuditReport rep;
    std::string err;
    REQUIRE(GenesisTraceAuditor::AuditJointControlExperiment(c, b, cand, rep, err));
    REQUIRE(rep.verdict == GenesisAuditVerdict::FixedConditionViolated);
    REQUIRE(rep.exit_code == 16);
    REQUIRE(rep.violated_pinned_parameters.size() == 1);
    REQUIRE(rep.violated_pinned_parameters[0] == "load_mass");
  }

  // PoC5: Missing PhysicsMetricSample on Candidate (or Baseline) MUST be IncompleteEvidence (exit 12)!
  {
    GenesisAuditCase c;
    c.schema_version = std::string(kGenesisCaseSchemaVersion);
    c.case_id = "poc5_missing_metric";
    c.required_qualification_level = QualificationLevel::LevelA_ReadOnlyTraceAudit;
    c.pinned_parameters = {"load_mass", "pivot_pos"};

    const auto b = make_valid_step_trace(
        QualificationLevel::LevelA_ReadOnlyTraceAudit, "pose_A", "ramp", "rk4", "",
        "120.0", "12.500", true);
    const auto cand = make_valid_step_trace(
        QualificationLevel::LevelA_ReadOnlyTraceAudit, "pose_A", "ramp", "rk4", "",
        "120.0", "12.500", false);
    GenesisAuditReport rep;
    std::string err;
    REQUIRE(GenesisTraceAuditor::AuditJointControlExperiment(c, b, cand, rep, err));
    REQUIRE(rep.verdict == GenesisAuditVerdict::IncompleteEvidence);
    REQUIRE(rep.exit_code == 12);

    // Reverse: Candidate-only metric missing on Baseline ALSO returns IncompleteEvidence (exit 12)!
    GenesisAuditReport rep_rev;
    REQUIRE(GenesisTraceAuditor::AuditJointControlExperiment(c, cand, b, rep_rev, err));
    REQUIRE(rep_rev.verdict == GenesisAuditVerdict::IncompleteEvidence);
    REQUIRE(rep_rev.exit_code == 12);
  }

  // Edge cases: empty trace, step_pos=0 missing end marker, Aborted deduplication, stale AsyncEvalResult(discarded=false).
  {
    GenesisAuditCase c;
    c.schema_version = std::string(kGenesisCaseSchemaVersion);
    c.case_id = "edge_empty_and_step0";
    c.required_qualification_level = QualificationLevel::LevelA_ReadOnlyTraceAudit;
    c.pinned_parameters = {"load_mass", "pivot_pos"};

    auto b = make_valid_step_trace(
        QualificationLevel::LevelA_ReadOnlyTraceAudit, "pose_A", "ramp", "rk4", "",
        "120.0", "12.500", false);
    auto cand_empty = b;
    cand_empty.events.clear();
    GenesisAuditReport rep;
    std::string err;
    REQUIRE(GenesisTraceAuditor::AuditJointControlExperiment(c, b, cand_empty, rep, err));
    REQUIRE(rep.verdict == GenesisAuditVerdict::IncompleteEvidence);
    REQUIRE(rep.exit_code == 12);

    // Explicit Aborted StepEndMarker emits exactly one MissingEvidenceUnknownSpan (no duplicate).
    auto cand_aborted = b;
    cand_aborted.events.back().end_status = GenesisEndStatus::Aborted;
    GenesisAuditReport rep_ab;
    REQUIRE(GenesisTraceAuditor::AuditJointControlExperiment(c, b, cand_aborted, rep_ab, err));
    REQUIRE(rep_ab.verdict == GenesisAuditVerdict::IncompleteEvidence);
    size_t unk_count = 0;
    for (const auto& f : rep_ab.findings) {
      if (f.category == "MissingEvidenceUnknownSpan") ++unk_count;
    }
    REQUIRE(unk_count == 1);

    // step_pos == 0 without StepEndMarker is NOT skipped.
    auto cand_s0 = b;
    GenesisTraceEvent ev0;
    ev0.step_pos = 0;
    ev0.causal_key = GenesisCausalKey{"S1", "R1", 1, 1};
    ev0.event_kind = GenesisEventKind::ControlCommandIssued;
    ev0.raw_locator = "trace#0";
    cand_s0.events.insert(cand_s0.events.begin(), ev0);
    GenesisAuditReport rep_s0;
    REQUIRE(GenesisTraceAuditor::AuditJointControlExperiment(c, b, cand_s0, rep_s0, err));
    REQUIRE(rep_s0.verdict == GenesisAuditVerdict::IncompleteEvidence);
    REQUIRE(rep_s0.exit_code == 12);
  }
}
