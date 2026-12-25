#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include "replaydelta/protocols/tracedesk/evidence_bundle.hpp"

#include <string>

using namespace replaydelta::protocols::tracedesk;
using namespace replaydelta::tests;

TEST_CASE("Phase 3B: TraceDesk 5-tuple EvidenceBundle packing, tamper detection, and all 6 StaleEvidence triggers",
          "[phase3b]") {
  TempDir tmp("rd_p3b_bundle_");
  const auto pipe_dir = tmp.child("case2a_pipe");
  const auto case_file = case_path("four_orders_repeat_trunc/case_2a.json");

  // Run Phase 1 pipeline to produce a genuine report.json on disk.
  const CliRunResult pipe_res = run_cli(
      {"pipeline", "--case", case_file.string(), "--out-dir", pipe_dir.string()});
  REQUIRE(pipe_res.exit_code == 0);

  const auto report_json = pipe_dir / "report.json";
  ConditionSnapshot base_cond;
  base_cond.initial_state = "EmptyBook";
  base_cond.rule_version = "price_time_fifo_v1";
  base_cond.read_order = "BizSeqOrder";
  base_cond.physical_tolerance = "exact_integer_lots";
  base_cond.input_sha256 = "7b79d0239269d70d062714185d7d08d2abf74119df947bafcbfe18aa9bc1a9e4";
  // Let PackFromFiles auto-populate concrete git_commit build IDs from report.json (if any).
  EvidenceBundle bundle;
  std::string err;
  REQUIRE(EvidenceBundleManager::PackFromFiles(
      case_file,
      report_json,
      "policy.orderbook.strict.v1",
      "LevelB_FullInitialRerun",
      base_cond,
      bundle,
      err));
  base_cond = bundle.conditions;

  REQUIRE(bundle.human_signoff.status == SignoffStatus::PendingHumanSignoff);
  REQUIRE_FALSE(bundle.case_sha256.empty());
  REQUIRE_FALSE(bundle.report_json_sha256.empty());
  REQUIRE_FALSE(bundle.bundle_core_sha256.empty());
  REQUIRE_FALSE(bundle.baseline_build_id.empty());
  REQUIRE_FALSE(bundle.candidate_build_id.empty());

  // 1. Clean verify with matching files and matching conditions -> Valid (exit 0).
  const auto v_ok = EvidenceBundleManager::Verify(bundle, case_file, report_json, base_cond);
  REQUIRE(v_ok.status == BundleValidityStatus::Valid);
  REQUIRE(v_ok.exit_code == 0);

  // 1b. PoC6: Tampering an UNSIGNED bundle's 5-tuple, source_verdict, or qualification_level -> TamperedEvidence (exit 18)!
  {
    auto b_pol = bundle;
    b_pol.compare_policy_id = "TAMPERED_POLICY";
    const auto r1 = EvidenceBundleManager::Verify(b_pol, case_file, report_json, base_cond);
    REQUIRE(r1.status == BundleValidityStatus::TamperedEvidence);
    REQUIRE(r1.exit_code == 18);

    auto b_verd = bundle;
    b_verd.source_verdict = "TAMPERED_VERDICT";
    const auto r2 = EvidenceBundleManager::Verify(b_verd, case_file, report_json, base_cond);
    REQUIRE(r2.status == BundleValidityStatus::TamperedEvidence);
    REQUIRE(r2.exit_code == 18);

    auto b_lvl = bundle;
    b_lvl.qualification_level = "BOGUS_LEVEL";
    const auto r3 = EvidenceBundleManager::Verify(b_lvl, case_file, report_json, base_cond);
    REQUIRE(r3.status == BundleValidityStatus::TamperedEvidence);
    REQUIRE(r3.exit_code == 18);

    // Even if tampered bundle tries Rejected signoff, RecordHumanSignoff MUST reject it!
    REQUIRE_FALSE(EvidenceBundleManager::RecordHumanSignoff(
        b_pol, "human_engineer", "eng_alice", SignoffStatus::Rejected,
        "Attempting signoff on tampered bundle", "2026-12-24T07:31:30Z", base_cond, err));
    REQUIRE_FALSE(EvidenceBundleManager::RecordHumanSignoff(
        b_pol, "human_engineer", "eng_alice", SignoffStatus::Approved,
        "Attempting approve on tampered bundle", "2026-12-24T07:31:31Z", base_cond, err));
    REQUIRE(b_pol.human_signoff.status == SignoffStatus::PendingHumanSignoff);
  }

  // 2. AI advisory hypothesis can be attached without altering deterministic validity or signoff!
  REQUIRE(EvidenceBundleManager::AttachAiAdvisoryHypothesis(
      bundle, "ai-hypothesis-agent", "Suggest checking cancel edge case next",
      "Run Case 3B", "2026-12-24T07:30:00Z", err));
  REQUIRE(bundle.advisory_hypotheses.size() == 1);
  REQUIRE(bundle.advisory_hypotheses[0].non_authoritative);
  REQUIRE(bundle.advisory_hypotheses[0].author_kind == "ai_advisory");
  REQUIRE(bundle.human_signoff.status == SignoffStatus::PendingHumanSignoff);

  // 3. AI attempting to sign off as Approved MUST be rejected!
  REQUIRE_FALSE(EvidenceBundleManager::RecordHumanSignoff(
      bundle, "ai_assistant", "bot-1", SignoffStatus::Approved,
      "Auto-approve", "2026-12-24T07:31:00Z", base_cond, err));
  REQUIRE(err.find("HumanSignoffRequired") != std::string::npos);
  REQUIRE(bundle.human_signoff.status == SignoffStatus::PendingHumanSignoff);

  // 3b. Blocker #1: Stale bundle MUST reject BOTH Approved AND Rejected signoff!
  {
    auto stale_cond = base_cond;
    stale_cond.rule_version = "pro_rata_by_resting_v1";
    REQUIRE_FALSE(EvidenceBundleManager::RecordHumanSignoff(
        bundle, "human_engineer", "eng_alice", SignoffStatus::Approved,
        "Approve under stale condition", "2026-12-24T07:31:40Z", stale_cond, err));
    REQUIRE_FALSE(EvidenceBundleManager::RecordHumanSignoff(
        bundle, "human_engineer", "eng_alice", SignoffStatus::Rejected,
        "Reject under stale condition", "2026-12-24T07:31:41Z", stale_cond, err));
    REQUIRE(bundle.human_signoff.status == SignoffStatus::PendingHumanSignoff);
  }

  // 4. Human engineer signoff succeeds and locks bundle_core_sha256_at_signoff.
  REQUIRE(EvidenceBundleManager::RecordHumanSignoff(
      bundle, "human_engineer", "eng_alice", SignoffStatus::Approved,
      "Verified all 4 orders", "2026-12-24T07:32:00Z", base_cond, err));
  REQUIRE(bundle.human_signoff.status == SignoffStatus::Approved);
  REQUIRE(EvidenceBundleManager::Verify(bundle, case_file, report_json, base_cond).status ==
          BundleValidityStatus::Valid);

  // 4b. Tampering an Approved bundle and trying to overwrite with Rejected signoff MUST fail!
  {
    auto tampered_signed = bundle;
    tampered_signed.compare_policy_id = "TAMPERED_AFTER_SIGNOFF";
    REQUIRE_FALSE(EvidenceBundleManager::RecordHumanSignoff(
        tampered_signed, "human_engineer", "eng_bob", SignoffStatus::Rejected,
        "Trying to re-seal tampered bundle", "2026-12-24T07:33:00Z", base_cond, err));
    REQUIRE(EvidenceBundleManager::Verify(tampered_signed, case_file, report_json, base_cond).status ==
            BundleValidityStatus::TamperedEvidence);
  }

  // 5. Test ALL 6 critical condition changes -> EVERY single one triggers StaleInvalidatedForNewCondition (exit 17)!
  auto expect_stale = [&](ConditionSnapshot modified, const std::string& expected_key) {
    const auto vr = EvidenceBundleManager::Verify(bundle, case_file, report_json, modified);
    REQUIRE(vr.status == BundleValidityStatus::StaleInvalidatedForNewCondition);
    REQUIRE(vr.exit_code == 17);
    REQUIRE(vr.effective_signoff_status == "StaleInvalidatedForNewCondition");
    REQUIRE(vr.invalidated_by_conditions.size() == 1);
    REQUIRE(vr.invalidated_by_conditions[0] == expected_key);
  };

  { auto c = base_cond; c.initial_state = "SnapshotRef@seq100"; expect_stale(c, "initial_state"); }
  { auto c = base_cond; c.rule_version = "pro_rata_by_resting_v1"; expect_stale(c, "rule_version"); }
  { auto c = base_cond; c.read_order = "LogTimeOrder"; expect_stale(c, "read_order"); }
  { auto c = base_cond; c.physical_tolerance = "0.010 mm"; expect_stale(c, "physical_tolerance"); }
  { auto c = base_cond; c.input_sha256 = std::string(64, 'f'); expect_stale(c, "input_sha256"); }
  { auto c = base_cond; c.candidate_build_id = "commit_cand_002"; expect_stale(c, "build_ids"); }

  // 6. Tampering report.json on disk -> TamperedEvidence (exit 18)!
  const auto tampered_report = tmp.child("tampered_report.json");
  write_text_file(tampered_report, read_text_file(report_json) + " ");
  const auto v_tampered = EvidenceBundleManager::Verify(bundle, case_file, tampered_report, base_cond);
  REQUIRE(v_tampered.status == BundleValidityStatus::TamperedEvidence);
  REQUIRE(v_tampered.exit_code == 18);
  REQUIRE(v_tampered.effective_signoff_status == "InvalidatedTampered");
}

TEST_CASE("Phase 3B: CLI bundle-pack and bundle-verify end-to-end with Genesis report",
          "[phase3b]") {
  TempDir tmp("rd_p3b_cli_");
  const auto gen_dir = tmp.child("genesis_out");
  const auto gen_case = case_path("phase3_protocols/genesis_pivot_load_isolated/case.json");

  const CliRunResult gen_res = run_cli(
      {"genesis-audit", "--case", gen_case.string(), "--out-dir", gen_dir.string()});
  REQUIRE(gen_res.exit_code == 0);

  const auto cond_file = tmp.child("cond.json");
  write_text_file(cond_file, R"json({
    "initial_state": "mech_pose_01",
    "rule_version": "genesis_isolated_pivot_v1",
    "read_order": "step_pos_asc",
    "physical_tolerance": "peak_stress:10.000MPa",
    "input_sha256": "",
    "baseline_build_id": "genesis-sim-20261224",
    "candidate_build_id": "genesis-sim-20261224"
  })json");

  const auto bundle_path = tmp.child("bundle.json");
  const CliRunResult pack_res = run_cli({
      "bundle-pack",
      "--case", gen_case.string(),
      "--report", (gen_dir / "genesis_report.json").string(),
      "--policy-id", "policy.genesis.isolated.v1",
      "--level", "LevelB",
      "--conditions", cond_file.string(),
      "--out", bundle_path.string()});
  INFO("stderr: " << pack_res.stderr_text);
  REQUIRE(pack_res.exit_code == 0);

  const auto packed_bundle_j = read_json_file(bundle_path);
  const std::string resolved_input_sha = packed_bundle_j["conditions"]["input_sha256"].get<std::string>();
  REQUIRE(resolved_input_sha.size() == 64);

  const auto cond_resolved_file = tmp.child("cond_resolved.json");
  write_text_file(cond_resolved_file, packed_bundle_j["conditions"].dump(2) + "\n");

  // Verify with unchanged conditions -> exit 0.
  const auto ver_ok_dir = tmp.child("verify_ok");
  const CliRunResult ver_ok = run_cli({
      "bundle-verify",
      "--bundle", bundle_path.string(),
      "--case", gen_case.string(),
      "--report", (gen_dir / "genesis_report.json").string(),
      "--new-conditions", cond_resolved_file.string(),
      "--out-dir", ver_ok_dir.string()});
  REQUIRE(ver_ok.exit_code == 0);

  // Verify with altered physical_tolerance -> StaleInvalidatedForNewCondition (exit 17).
  const auto cond_changed = tmp.child("cond_changed.json");
  auto changed_j = packed_bundle_j["conditions"];
  changed_j["physical_tolerance"] = "peak_stress:5.000MPa";
  write_text_file(cond_changed, changed_j.dump(2) + "\n");
  const auto ver_stale_dir = tmp.child("verify_stale");
  const CliRunResult ver_stale = run_cli({
      "bundle-verify",
      "--bundle", bundle_path.string(),
      "--case", gen_case.string(),
      "--report", (gen_dir / "genesis_report.json").string(),
      "--new-conditions", cond_changed.string(),
      "--out-dir", ver_stale_dir.string()});
  REQUIRE(ver_stale.exit_code == 17);
  const auto stale_j = read_json_file(ver_stale_dir / "bundle_verify_report.json");
  REQUIRE(stale_j["validity_status"] == "StaleInvalidatedForNewCondition");
  REQUIRE(stale_j["invalidated_by_conditions"].size() == 1);
  REQUIRE(stale_j["invalidated_by_conditions"][0] == "physical_tolerance");

  // PoC2: Attempting to pack a LevelB report as --level LevelC MUST fail with exit 2 (no silent upgrade!).
  const CliRunResult upgrade_res = run_cli({
      "bundle-pack",
      "--case", gen_case.string(),
      "--report", (gen_dir / "genesis_report.json").string(),
      "--policy-id", "policy.genesis.isolated.v1",
      "--level", "LevelC",
      "--conditions", cond_file.string(),
      "--out", tmp.child("forbidden_upgrade.json").string()});
  REQUIRE(upgrade_res.exit_code == 2);
  REQUIRE(upgrade_res.stderr_text.find("QualificationLevelUpgradeForbidden") != std::string::npos);

  // Packing without --conditions auto-populates input_sha256 from Genesis trace hashes!
  const auto auto_bundle_path = tmp.child("auto_bundle.json");
  const CliRunResult auto_pack_res = run_cli({
      "bundle-pack",
      "--case", gen_case.string(),
      "--report", (gen_dir / "genesis_report.json").string(),
      "--policy-id", "policy.genesis.isolated.v1",
      "--level", "LevelB",
      "--out", auto_bundle_path.string()});
  REQUIRE(auto_pack_res.exit_code == 0);
  const auto auto_j = read_json_file(auto_bundle_path);
  REQUIRE(auto_j["conditions"]["input_sha256"].get<std::string>().size() == 64);

  // Conflicting build ID in --conditions vs Genesis report MUST be rejected (no silent override!).
  const auto bad_build_cond = tmp.child("bad_build_cond.json");
  write_text_file(bad_build_cond, R"json({
    "baseline_build_id": "forged-build-id",
    "candidate_build_id": "genesis-sim-20261224"
  })json");
  const CliRunResult conflict_res = run_cli({
      "bundle-pack",
      "--case", gen_case.string(),
      "--report", (gen_dir / "genesis_report.json").string(),
      "--policy-id", "policy.genesis.isolated.v1",
      "--level", "LevelB",
      "--conditions", bad_build_cond.string(),
      "--out", tmp.child("conflict_bundle.json").string()});
  REQUIRE(conflict_res.exit_code == 2);
  REQUIRE(conflict_res.stderr_text.find("BuildIdConflict") != std::string::npos);
}
