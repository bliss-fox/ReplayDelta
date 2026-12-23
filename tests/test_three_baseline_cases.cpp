#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include <string>
#include <vector>

using namespace replaydelta::core;
using namespace replaydelta::tests;

namespace {

void check_report_json_markdown_consistency(const std::filesystem::path& out_dir,
                                            int expected_exit,
                                            std::string_view expected_case_id,
                                            std::string_view expected_attribution) {
  const auto json_path = out_dir / "report.json";
  const auto md_path = out_dir / "report.md";
  REQUIRE(std::filesystem::exists(json_path));
  REQUIRE(std::filesystem::exists(md_path));

  const nlohmann::json rj = read_json_file(json_path);
  const std::string md = read_text_file(md_path);

  CHECK(rj.at("schema_version") == "rd.report.v1");
  CHECK(rj.at("case_id") == std::string(expected_case_id));
  CHECK(rj.at("verdict").at("exit_code") == expected_exit);
  CHECK(rj.at("verdict").at("attribution_status") == std::string(expected_attribution));

  CHECK(md.find(std::string(expected_case_id)) != std::string::npos);
  CHECK(md.find(std::string(expected_attribution)) != std::string::npos);

  if (!rj.at("first_input_diff").is_null()) {
    const auto& d = rj.at("first_input_diff");
    CHECK(md.find(d.at("finding_id").get<std::string>()) != std::string::npos);
    CHECK(md.find(d.at("baseline_locator").get<std::string>()) != std::string::npos);
    CHECK(md.find(d.at("candidate_locator").get<std::string>()) != std::string::npos);
  }
  if (!rj.at("first_observable_diff").is_null()) {
    const auto& d = rj.at("first_observable_diff");
    CHECK(md.find(d.at("finding_id").get<std::string>()) != std::string::npos);
    CHECK(md.find(d.at("baseline_locator").get<std::string>()) != std::string::npos);
    CHECK(md.find(d.at("candidate_locator").get<std::string>()) != std::string::npos);
  }
  for (const auto& u : rj.at("unknown_intervals")) {
    CHECK(md.find(u.at("finding_id").get<std::string>()) != std::string::npos);
    CHECK(md.find(u.at("raw_locator").get<std::string>()) != std::string::npos);
  }
  for (const auto& v : rj.at("baseline_violations")) {
    CHECK(md.find(v.at("finding_id").get<std::string>()) != std::string::npos);
    CHECK(md.find(v.at("raw_locator").get<std::string>()) != std::string::npos);
  }
  for (const auto& v : rj.at("candidate_violations")) {
    CHECK(md.find(v.at("finding_id").get<std::string>()) != std::string::npos);
    CHECK(md.find(v.at("raw_locator").get<std::string>()) != std::string::npos);
  }
  for (const auto& r : rj.at("repeatability_conflicts")) {
    CHECK(md.find(r.at("finding_id").get<std::string>()) != std::string::npos);
    CHECK(md.find(r.at("run1_locator").get<std::string>()) != std::string::npos);
  }
}

} // namespace

TEST_CASE("CLI pipeline executes all six Phase 1 baseline cases with exact exit codes and reports",
          "[baseline]") {
  // Case 1: four_orders_reordered -> exit 11 (SuspendedInputMismatch)
  {
    TempDir out_dir;
    const auto res = run_cli({
        "pipeline",
        "--case",
        case_path("four_orders_reordered/case.json").string(),
        "--out-dir",
        out_dir.path().string(),
    });
    INFO("stderr: " << res.stderr_text);
    REQUIRE(res.exit_code == 11);
    check_report_json_markdown_consistency(
        out_dir.path(), 11, "four_orders_reordered", "SuspendedInputMismatch");

    const nlohmann::json rj = read_json_file(out_dir.child("report.json"));
    CHECK(rj.at("verdict").at("prefix_input_status") == "PrefixInputMismatch");
    CHECK(rj.at("verdict").at("evidence_completeness") == "Complete");
    CHECK(rj.at("verdict").at("comparability_verdict") == "InputOrderMismatch");
    CHECK(rj.at("first_input_diff").at("input_pos") == 1);
    CHECK(rj.at("first_observable_diff").at("input_pos") == 3);
    CHECK(rj.at("baseline_violations").empty());
    CHECK(rj.at("candidate_violations").empty());
  }

  // Case 2A: four_orders_repeat_clean -> exit 0 (ComparableMatch)
  {
    TempDir out_dir;
    const auto res = run_cli({
        "pipeline",
        "--case",
        case_path("four_orders_repeat_trunc/case_2a.json").string(),
        "--out-dir",
        out_dir.path().string(),
    });
    INFO("stderr: " << res.stderr_text);
    REQUIRE(res.exit_code == 0);
    check_report_json_markdown_consistency(
        out_dir.path(), 0, "four_orders_repeat_clean", "ComparableMatch");

    const nlohmann::json rj = read_json_file(out_dir.child("report.json"));
    CHECK(rj.at("baseline").at("repeatability_status") == "Passed");
    CHECK(rj.at("candidate").at("repeatability_status") == "Passed");
    CHECK(rj.at("verdict").at("queue_order_comparison_status") == "Matched");
    CHECK(rj.at("first_input_diff").is_null());
    CHECK(rj.at("first_observable_diff").is_null());
    REQUIRE(rj.at("aligned_slots").size() == 4);
    CHECK(rj.at("aligned_slots").at(0).at("valid_zero_output") == true);
    CHECK(rj.at("aligned_slots").at(1).at("valid_zero_output") == true);
    CHECK(rj.at("baseline_violations").empty());
    CHECK(rj.at("candidate_violations").empty());
  }

  // Case 2B-i: four_orders_trunc_abort -> exit 12 (InsufficientEvidence)
  {
    TempDir out_dir;
    const auto res = run_cli({
        "pipeline",
        "--case",
        case_path("four_orders_repeat_trunc/case_2b_trunc.json").string(),
        "--out-dir",
        out_dir.path().string(),
    });
    INFO("stderr: " << res.stderr_text);
    REQUIRE(res.exit_code == 12);
    check_report_json_markdown_consistency(
        out_dir.path(), 12, "four_orders_trunc_abort", "InsufficientEvidence");

    const nlohmann::json rj = read_json_file(out_dir.child("report.json"));
    CHECK(rj.at("verdict").at("evidence_completeness") == "IncompleteEvidence");
    CHECK(rj.at("verdict").at("observed_prefix_start") == 1);
    CHECK(rj.at("verdict").at("observed_prefix_end") == 2);
    REQUIRE(rj.at("unknown_intervals").size() == 1);
    CHECK(rj.at("unknown_intervals").at(0).at("side") == "Candidate");
    CHECK(rj.at("unknown_intervals").at(0).at("start_pos") == 3);
    CHECK(rj.at("unknown_intervals").at(0).at("end_pos") == 4);
    CHECK(rj.at("unknown_intervals").at(0).at("reason") == "MissingEndMarker");
    CHECK(rj.at("candidate_violations").empty());
    REQUIRE(rj.at("candidate_accounting").size() == 3);
    for (const auto& acct : rj.at("candidate_accounting")) {
      CHECK(acct.at("conservation_status") == "Indeterminate");
    }
  }

  // Case 2B-ii: four_orders_noindex_unreadable -> exit 12 (InsufficientEvidence / UnreadableInput)
  {
    TempDir out_dir;
    const auto res = run_cli({
        "pipeline",
        "--case",
        case_path("four_orders_repeat_trunc/case_2b_noindex.json").string(),
        "--out-dir",
        out_dir.path().string(),
    });
    INFO("stderr: " << res.stderr_text);
    REQUIRE(res.exit_code == 12);
    check_report_json_markdown_consistency(
        out_dir.path(), 12, "four_orders_noindex_unreadable", "InsufficientEvidence");

    const nlohmann::json rj = read_json_file(out_dir.child("report.json"));
    CHECK(rj.at("verdict").at("prefix_input_status") == "UnreadableInput");
    CHECK(rj.at("candidate").at("mcap_read_ok") == false);
    CHECK(rj.at("first_input_diff").is_null());
    CHECK(rj.at("first_observable_diff").is_null());
    REQUIRE(rj.at("unknown_intervals").size() == 1);
    CHECK(rj.at("unknown_intervals").at(0).at("side") == "Candidate");
    CHECK(rj.at("unknown_intervals").at(0).at("start_pos") == 1);
    CHECK(rj.at("unknown_intervals").at(0).at("end_pos") == 4);
    CHECK(rj.at("unknown_intervals").at(0).at("reason") == "NoMessageIndex");
  }

  // Case 3: four_orders_buyer_swap -> exit 10 (ComparableDivergence + FifoPriorityViolation)
  {
    TempDir out_dir;
    const auto res = run_cli({
        "pipeline",
        "--case",
        case_path("four_orders_buyer_swap/case.json").string(),
        "--out-dir",
        out_dir.path().string(),
    });
    INFO("stderr: " << res.stderr_text);
    REQUIRE(res.exit_code == 10);
    check_report_json_markdown_consistency(
        out_dir.path(), 10, "four_orders_buyer_swap", "ComparableDivergence");

    const nlohmann::json rj = read_json_file(out_dir.child("report.json"));
    CHECK(rj.at("verdict").at("queue_order_comparison_status") == "Matched");
    CHECK(rj.at("first_input_diff").is_null());
    REQUIRE_FALSE(rj.at("first_observable_diff").is_null());
    CHECK(rj.at("first_observable_diff").at("input_pos") == 3);
    CHECK(rj.at("first_observable_diff").at("field_name") == "counterparty_order_id");
    CHECK(rj.at("first_observable_diff").at("baseline_value") == "A");
    CHECK(rj.at("first_observable_diff").at("candidate_value") == "B");
    CHECK(rj.at("baseline_violations").empty());
    REQUIRE(rj.at("candidate_violations").size() == 1);
    CHECK(rj.at("candidate_violations").at(0).at("kind") == "FifoPriorityViolation");
  }

  // Case 3B: partial_cancel_both_wrong -> exit 14 (BothBuildsViolatedInvariant)
  {
    TempDir out_dir;
    const auto res = run_cli({
        "pipeline",
        "--case",
        case_path("partial_cancel_both_wrong/case.json").string(),
        "--out-dir",
        out_dir.path().string(),
    });
    INFO("stderr: " << res.stderr_text);
    REQUIRE(res.exit_code == 14);
    check_report_json_markdown_consistency(
        out_dir.path(), 14, "partial_cancel_both_wrong", "BothBuildsViolatedInvariant");

    const nlohmann::json rj = read_json_file(out_dir.child("report.json"));
    CHECK(rj.at("first_input_diff").is_null());
    CHECK(rj.at("first_observable_diff").is_null());
    REQUIRE(rj.at("baseline_violations").size() == 1);
    REQUIRE(rj.at("candidate_violations").size() == 1);
    CHECK(rj.at("baseline_violations").at(0).at("kind") == "ConservationViolation");
    CHECK(rj.at("candidate_violations").at(0).at("kind") == "ConservationViolation");
  }
}

TEST_CASE("CLI subcommands handle preflight SHA-256 failure (exit 2), verify-repeat, and repeatability failure (exit 15)",
          "[baseline]") {
  TempDir tmp;

  // 1. Tampered input_sha256 in a copied case.json triggers preflight exit 2.
  const auto bad_archive = tmp.child("orders_4.mcap");
  std::filesystem::copy_file(
      case_path("four_orders_repeat_trunc/orders_4.mcap"), bad_archive);
  nlohmann::json bad_case = read_json_file(case_path("four_orders_repeat_trunc/case_2a.json"));
  bad_case["input_sha256"] = std::string(64, 'f');
  const auto bad_case_path = tmp.child("bad_case.json");
  write_text_file(bad_case_path, bad_case.dump(2) + "\n");

  const auto preflight_res = run_cli({
      "run",
      "--case",
      bad_case_path.string(),
      "--side",
      "baseline",
      "--out",
      tmp.child("should_not_pass.jsonl").string(),
  });
  CHECK(preflight_res.exit_code == 2);

  // 2. verify-repeat succeeds (exit 0) on clean deterministic case.
  const auto rep_ok = run_cli({
      "verify-repeat",
      "--case",
      case_path("four_orders_repeat_trunc/case_2a.json").string(),
      "--side",
      "both",
      "--runs",
      "2",
      "--out-dir",
      tmp.child("rep_ok").string(),
  });
  INFO("stderr: " << rep_ok.stderr_text);
  CHECK(rep_ok.exit_code == 0);

  // 3. Repeatability failure path via CLI `compare` returns exit 15 and writes repeatability_conflicts.
  const auto r1_path = tmp.child("r1.jsonl");
  const auto r2_path = tmp.child("r2.jsonl");
  const auto cand_path = tmp.child("cand.jsonl");
  const auto case_2a = case_path("four_orders_repeat_trunc/case_2a.json");

  REQUIRE(run_cli({"run", "--case", case_2a.string(), "--side", "baseline", "--out", r1_path.string()}).exit_code == 0);
  REQUIRE(run_cli({"run",
                   "--case",
                   case_2a.string(),
                   "--side",
                   "baseline",
                   "--engine",
                   "reference_book",
                   "--fault-profile",
                   "swap-first-two-buyers",
                   "--out",
                   r2_path.string()})
              .exit_code == 0);
  REQUIRE(run_cli({"run", "--case", case_2a.string(), "--side", "candidate", "--out", cand_path.string()}).exit_code == 0);

  const auto cmp_out = tmp.child("cmp_rep_fail");
  const auto rep_fail = run_cli({
      "compare",
      "--case",
      case_2a.string(),
      "--baseline",
      r1_path.string(),
      "--candidate",
      cand_path.string(),
      "--baseline-repeat",
      "Failed",
      "--baseline-repeat-pair",
      r1_path.string(),
      r2_path.string(),
      "--out-dir",
      cmp_out.string(),
  });
  INFO("stderr: " << rep_fail.stderr_text);
  REQUIRE(rep_fail.exit_code == 15);
  check_report_json_markdown_consistency(
      cmp_out, 15, "four_orders_repeat_clean", "SuspendedNonDeterministic");

  const nlohmann::json rj = read_json_file(cmp_out / "report.json");
  CHECK(rj.at("verdict").at("comparability_verdict") == "SelfRepeatabilityFailed");
  REQUIRE(rj.at("repeatability_conflicts").size() == 1);
  CHECK(rj.at("repeatability_conflicts").at(0).at("run_side") == "Baseline");
}
