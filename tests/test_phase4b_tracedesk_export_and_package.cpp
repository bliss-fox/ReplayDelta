#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include "replaydelta/protocols/tracedesk/evidence_bundle.hpp"
#include "replaydelta/protocols/tracedesk/tracedesk_exporter.hpp"

#include <filesystem>
#include <string>

using namespace replaydelta::protocols::tracedesk;
using namespace replaydelta::tests;

TEST_CASE("Phase 4B: CLI bundle-advise, bundle-signoff, and TraceDesk v0.2 atomic export",
          "[phase4b]") {
  TempDir tmp("rd_p4b_tracedesk_");
  const auto gen_dir = tmp.child("genesis_out");
  const auto gen_case = case_path("phase3_protocols/genesis_pivot_load_isolated/case.json");

  REQUIRE(run_cli({"genesis-audit", "--case", gen_case.string(), "--out-dir", gen_dir.string()}).exit_code == 0);
  const auto report_json = gen_dir / "genesis_report.json";
  const auto bundle_path = tmp.child("bundle.json");

  REQUIRE(run_cli({
              "bundle-pack",
              "--case", gen_case.string(),
              "--report", report_json.string(),
              "--policy-id", "policy.genesis.isolated.v1",
              "--level", "LevelB",
              "--out", bundle_path.string()})
              .exit_code == 0);

  // 1. Attach AI advisory hypothesis via CLI -> preserves PendingHumanSignoff & Valid status.
  const CliRunResult adv_res = run_cli({
      "bundle-advise",
      "--bundle", bundle_path.string(),
      "--author-id", "ai-hypothesis-agent",
      "--summary", "Check pivot stress sensitivity across damping steps",
      "--next-check", "Sweep viscous damping",
      "--timestamp", "2026-12-24T09:15:00Z"});
  INFO("advise stderr: " << adv_res.stderr_text);
  REQUIRE(adv_res.exit_code == 0);

  // 2. Unsigned TraceDesk export -> ownerDecision is null and decisions/decision-1.json does NOT exist.
  const auto td_unsigned = tmp.child("td_unsigned");
  const CliRunResult exp_uns = run_cli({
      "tracedesk-export",
      "--bundle", bundle_path.string(),
      "--case", gen_case.string(),
      "--report", report_json.string(),
      "--out-dir", td_unsigned.string(),
      "--matcher-key", "command"});
  INFO("export unsigned stderr: " << exp_uns.stderr_text);
  REQUIRE(exp_uns.exit_code == 0);
  const auto rev_uns = read_json_file(td_unsigned / "reviews/review-1.json");
  REQUIRE(rev_uns["schemaVersion"] == "td.review.check.v0.2");
  REQUIRE(rev_uns["status"] == "supported");
  REQUIRE(rev_uns["ownerDecision"].is_null());
  REQUIRE(rev_uns["advisoryHypotheses"].size() == 1);
  REQUIRE(rev_uns["advisoryHypotheses"][0]["nonAuthoritative"] == true);
  REQUIRE_FALSE(std::filesystem::exists(td_unsigned / "decisions/decision-1.json"));
  const auto matcher_j = read_json_file(td_unsigned / "ReplayDelta/matcher.json");
  REQUIRE(matcher_j["schema"] == 1);
  REQUIRE(matcher_j["key"] == "command");

  // 3. AI attempting CLI bundle-signoff MUST fail with exit 2 (HumanSignoffRequired).
  const CliRunResult bad_sign = run_cli({
      "bundle-signoff",
      "--bundle", bundle_path.string(),
      "--signer-kind", "ai_agent",
      "--signer-id", "bot-99",
      "--decision", "Approved",
      "--note", "Unauthorized AI approval",
      "--timestamp", "2026-12-24T09:16:00Z"});
  REQUIRE(bad_sign.exit_code == 2);
  REQUIRE(bad_sign.stderr_text.find("HumanSignoffRequired") != std::string::npos);

  // 4. Human engineer CLI signoff succeeds, and TraceDesk export now emits decisions/decision-1.json!
  const CliRunResult good_sign = run_cli({
      "bundle-signoff",
      "--bundle", bundle_path.string(),
      "--signer-kind", "human_engineer",
      "--signer-id", "eng_lin",
      "--decision", "Approved",
      "--note", "Isolated pivot trial verified",
      "--timestamp", "2026-12-24T09:17:00Z"});
  INFO("signoff stderr: " << good_sign.stderr_text);
  REQUIRE(good_sign.exit_code == 0);

  const auto td_signed = tmp.child("td_signed");
  REQUIRE(run_cli({
              "tracedesk-export",
              "--bundle", bundle_path.string(),
              "--case", gen_case.string(),
              "--report", report_json.string(),
              "--out-dir", td_signed.string()})
              .exit_code == 0);
  const auto rev_sig = read_json_file(td_signed / "reviews/review-1.json");
  REQUIRE(rev_sig["ownerDecision"]["status"] == "Approved");
  REQUIRE(rev_sig["ownerDecision"]["signerId"] == "eng_lin");
  REQUIRE(std::filesystem::exists(td_signed / "decisions/decision-1.json"));
  const auto dec_j = read_json_file(td_signed / "decisions/decision-1.json");
  REQUIRE(dec_j["schemaVersion"] == "td.review.decision.v0.2");
  REQUIRE(dec_j["decision"] == "Approved");

  // 5. Stale condition export returns exit 17, demotes review status to "unverified", drops ownerDecision & decisions/!
  const auto stale_cond = tmp.child("stale_cond.json");
  write_text_file(stale_cond, R"json({
    "initial_state": "changed_pose",
    "rule_version": "changed_rule",
    "read_order": "",
    "physical_tolerance": "",
    "input_sha256": "",
    "baseline_build_id": "genesis-sim-20261224",
    "candidate_build_id": "genesis-sim-20261224"
  })json");
  const auto td_stale = tmp.child("td_stale");
  const CliRunResult exp_stale = run_cli({
      "tracedesk-export",
      "--bundle", bundle_path.string(),
      "--case", gen_case.string(),
      "--report", report_json.string(),
      "--new-conditions", stale_cond.string(),
      "--out-dir", td_stale.string()});
  REQUIRE(exp_stale.exit_code == 17);
  const auto rev_stale = read_json_file(td_stale / "reviews/review-1.json");
  REQUIRE(rev_stale["status"] == "unverified");
  REQUIRE(rev_stale["ownerDecision"].is_null());
  REQUIRE_FALSE(std::filesystem::exists(td_stale / "decisions/decision-1.json"));

  // 6. Tampered bundle MUST be rejected by BOTH tracedesk-export AND bundle-advise (exit 18, zero writes)!
  const auto tampered_bundle = tmp.child("tampered_bundle.json");
  auto bj = read_json_file(bundle_path);
  bj["five_tuple"]["compare_policy_id"] = "TAMPERED_POLICY";
  write_text_file(tampered_bundle, bj.dump(2) + "\n");

  const auto adv_tamp_out = tmp.child("tampered_adv_out.json");
  const CliRunResult adv_tamp = run_cli({
      "bundle-advise",
      "--bundle", tampered_bundle.string(),
      "--author-id", "ai-hypothesis-agent",
      "--summary", "Must refuse tampered bundle",
      "--out", adv_tamp_out.string()});
  REQUIRE(adv_tamp.exit_code == 18);
  REQUIRE_FALSE(std::filesystem::exists(adv_tamp_out));

  const auto td_tamp = tmp.child("td_tampered");
  const CliRunResult exp_tamp = run_cli({
      "tracedesk-export",
      "--bundle", tampered_bundle.string(),
      "--case", gen_case.string(),
      "--report", report_json.string(),
      "--out-dir", td_tamp.string()});
  REQUIRE(exp_tamp.exit_code == 18);
  REQUIRE_FALSE(std::filesystem::exists(td_tamp / "reviews/review-1.json"));
}

TEST_CASE("Phase 4B: export-case packages self-contained rerunnable cases (OrderBook and Genesis)",
          "[phase4b]") {
  TempDir tmp("rd_p4b_pkg_");

  // 1a. Package an OrderBook case with flat-relative input_archive_path (verbatim preservation).
  {
    const auto src_case = case_path("four_orders_reordered/case.json");
    const auto pkg_dir = tmp.child("orderbook_pkg_flat");
    const CliRunResult exp = run_cli({
        "export-case",
        "--case", src_case.string(),
        "--out-dir", pkg_dir.string()});
    INFO("export-case stderr: " << exp.stderr_text);
    REQUIRE(exp.exit_code == 0);
    REQUIRE(std::filesystem::exists(pkg_dir / "package_manifest.json"));
    REQUIRE(std::filesystem::exists(pkg_dir / "RERUN.md"));
    const auto man = read_json_file(pkg_dir / "package_manifest.json");
    REQUIRE(man["schema_version"] == "rd.case.package.v1");
    REQUIRE(man["case_json_rewritten"] == false);

    // Rerun the exported standalone package directly with `pipeline` -> MUST reproduce exit 11 (InputOrderMismatch)!
    const auto rerun_dir = tmp.child("orderbook_rerun_flat");
    const CliRunResult rerun = run_cli({
        "pipeline",
        "--case", (pkg_dir / "case.json").string(),
        "--out-dir", rerun_dir.string()});
    REQUIRE(rerun.exit_code == 11);
  }

  // 1b. Package an OrderBook case whose input_archive_path traverses parent dirs -> rewritten + original_case.json kept!
  {
    const auto nested_dir = tmp.child("nested/sub");
    std::filesystem::create_directories(nested_dir);
    auto cj = read_json_file(case_path("four_orders_reordered/case.json"));
    std::filesystem::copy_file(
        case_path("four_orders_reordered/cross.mcap"),
        tmp.child("nested/cross.mcap"),
        std::filesystem::copy_options::overwrite_existing);
    cj["input_archive_path"] = "../cross.mcap";
    const auto nested_case = nested_dir / "case.json";
    write_text_file(nested_case, cj.dump(2) + "\n");

    const auto pkg_dir = tmp.child("orderbook_pkg_rewritten");
    const CliRunResult exp = run_cli({
        "export-case",
        "--case", nested_case.string(),
        "--out-dir", pkg_dir.string()});
    INFO("export-case rewritten stderr: " << exp.stderr_text);
    REQUIRE(exp.exit_code == 0);
    const auto man = read_json_file(pkg_dir / "package_manifest.json");
    REQUIRE(man["case_json_rewritten"] == true);
    REQUIRE(std::filesystem::exists(pkg_dir / "original_case.json"));
    REQUIRE(std::filesystem::exists(pkg_dir / "assets/cross.mcap"));

    const CliRunResult rerun = run_cli({
        "pipeline",
        "--case", (pkg_dir / "case.json").string(),
        "--out-dir", tmp.child("orderbook_rerun_rewritten").string()});
    REQUIRE(rerun.exit_code == 11);
  }

  // 2. Package a flat-relative Genesis case + report + bundle -> case.json preserved verbatim so bundle-verify passes!
  {
    const auto gen_case = case_path("phase3_protocols/genesis_pivot_load_isolated/case.json");
    const auto gen_out = tmp.child("gen_out");
    REQUIRE(run_cli({"genesis-audit", "--case", gen_case.string(), "--out-dir", gen_out.string()}).exit_code == 0);
    const auto bundle_p = tmp.child("gen_bundle.json");
    REQUIRE(run_cli({
                "bundle-pack",
                "--case", gen_case.string(),
                "--report", (gen_out / "genesis_report.json").string(),
                "--policy-id", "policy.genesis.v1",
                "--level", "LevelB",
                "--out", bundle_p.string()})
                .exit_code == 0);

    const auto pkg_dir = tmp.child("genesis_pkg");
    REQUIRE(run_cli({
                "export-case",
                "--case", gen_case.string(),
                "--report-dir", gen_out.string(),
                "--bundle", bundle_p.string(),
                "--out-dir", pkg_dir.string()})
                .exit_code == 0);

    const auto man = read_json_file(pkg_dir / "package_manifest.json");
    REQUIRE(man["case_json_rewritten"] == false);

    // Rerun genesis-audit AND bundle-verify directly from inside the exported package!
    REQUIRE(run_cli({
                "genesis-audit",
                "--case", (pkg_dir / "case.json").string(),
                "--out-dir", tmp.child("gen_pkg_rerun").string()})
                .exit_code == 0);
    REQUIRE(run_cli({
                "bundle-verify",
                "--bundle", (pkg_dir / "evidence/bundle.json").string(),
                "--case", (pkg_dir / "case.json").string(),
                "--report", (pkg_dir / "evidence/genesis_report.json").string()})
                .exit_code == 0);
  }

  // 3. Preflight rejects missing --report-dir without creating leftover files, and rejects absolute paths in case.json!
  {
    const auto bad_pkg_dir = tmp.child("should_not_exist_pkg");
    const CliRunResult bad_rep = run_cli({
        "export-case",
        "--case", case_path("four_orders_reordered/case.json").string(),
        "--report-dir", tmp.child("no_such_report_dir").string(),
        "--out-dir", bad_pkg_dir.string()});
    REQUIRE(bad_rep.exit_code == 2);
    REQUIRE_FALSE(std::filesystem::exists(bad_pkg_dir));

    auto abs_cj = read_json_file(case_path("four_orders_reordered/case.json"));
    abs_cj["input_archive_path"] = case_path("four_orders_reordered/cross.mcap").string();
    const auto abs_case = tmp.child("abs_case.json");
    write_text_file(abs_case, abs_cj.dump(2) + "\n");
    const auto abs_pkg_dir = tmp.child("abs_pkg_out");
    const CliRunResult bad_abs = run_cli({
        "export-case",
        "--case", abs_case.string(),
        "--out-dir", abs_pkg_dir.string()});
    REQUIRE(bad_abs.exit_code == 2);
    REQUIRE_FALSE(std::filesystem::exists(abs_pkg_dir));
  }
}
