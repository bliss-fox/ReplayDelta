#include <catch_amalgamated.hpp>

#include "replaydelta/adapters/orderbook/json_codecs.hpp"
#include "replaydelta/adapters/orderbook/mcap_fixture_writer.hpp"
#include "replaydelta/adapters/orderbook/orderbook_invariants.hpp"
#include "replaydelta/adapters/orderbook/orderbook_runner.hpp"
#include "replaydelta/adapters/orderbook/verdict_engine.hpp"
#include "replaydelta/core/util/utf8_path.hpp"
#include "replaydelta/recovery/recovery_suite.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>

using namespace replaydelta::adapters::orderbook;
using namespace replaydelta::core;
using namespace replaydelta::recovery;

namespace {

std::filesystem::path case_path(const std::string& rel) {
  return PathFromUtf8(REPLAYDELTA_SOURCE_DIR) / PathFromUtf8("cases") / PathFromUtf8(rel);
}

std::filesystem::path make_temp_dir(const std::string& tag) {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = std::filesystem::temp_directory_path() /
                   PathFromUtf8("rd_ob_test_" + tag + "_" + std::to_string(stamp));
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  return dir;
}

bool is_clean_ascii(const std::string& text) {
  return !text.empty() &&
         std::all_of(text.begin(), text.end(), [](unsigned char c) { return c >= 0x20 && c <= 0x7E; });
}

} // namespace

TEST_CASE("All classic OrderBook scenarios produce exact unified verdicts in-process", "[orderbook_recovery]") {
  DiffReport rep;
  std::string err;

  // 1. Clean match
  REQUIRE(CompareOrderBookCase(case_path("four_orders_repeat_trunc/case_2a.json"), rep, err));
  CHECK(rep.verdict == Verdict::Match);
  CHECK(rep.exit_code == 0);
  CHECK(rep.violations.empty());
  CHECK(is_clean_ascii(rep.summary));

  // 2. Buyer swap -> FIFO invariant violation (exit 11) with real event field diff
  REQUIRE(CompareOrderBookCase(case_path("four_orders_buyer_swap/case.json"), rep, err));
  CHECK(rep.verdict == Verdict::RuleViolation);
  CHECK(rep.exit_code == 11);
  CHECK_FALSE(rep.violations.empty());
  CHECK(is_clean_ascii(rep.summary));
  bool found_counterparty_diff = false;
  for (const auto& rec : rep.records) {
    for (const auto& fd : rec.field_diffs) {
      if (fd.field_path == "events.0.counterparty_order_id" &&
          fd.baseline_value == "A" && fd.candidate_value == "B") {
        found_counterparty_diff = true;
      }
    }
  }
  CHECK(found_counterparty_diff);

  // 3. Partial cancel both wrong -> 0 event diff yet BOTH sides violate invariants (exit 11)
  REQUIRE(CompareOrderBookCase(case_path("partial_cancel_both_wrong/case.json"), rep, err));
  CHECK(rep.verdict == Verdict::RuleViolation);
  CHECK(rep.exit_code == 11);
  CHECK(rep.total_field_diffs == 0);
  CHECK(rep.violations.size() >= 2);
  CHECK(is_clean_ascii(rep.summary));

  // 4. Input order mismatch (FileOrder vs LogTimeOrder) -> NOT_COMPARABLE (exit 12)
  REQUIRE(CompareOrderBookCase(case_path("four_orders_reordered/case.json"), rep, err));
  CHECK(rep.verdict == Verdict::NotComparable);
  CHECK(rep.exit_code == 12);
  REQUIRE(rep.first_input_diff.has_value());
  CHECK(is_clean_ascii(rep.summary));

  // 5. Truncated abort before CommandEndMarker -> NOT_COMPARABLE (exit 12)
  REQUIRE(CompareOrderBookCase(case_path("four_orders_repeat_trunc/case_2b_trunc.json"), rep, err));
  CHECK(rep.verdict == Verdict::NotComparable);
  CHECK(rep.exit_code == 12);
  CHECK(is_clean_ascii(rep.summary));

  // 6. Unindexed MCAP with LogTimeOrder -> NOT_COMPARABLE (exit 12)
  REQUIRE(CompareOrderBookCase(case_path("four_orders_repeat_trunc/case_2b_noindex.json"), rep, err));
  CHECK(rep.verdict == Verdict::NotComparable);
  CHECK(rep.exit_code == 12);
  CHECK(is_clean_ascii(rep.summary));

  // 7. Pro-Rata vs FIFO (both valid under own rules) -> DIFF (exit 10)
  REQUIRE(CompareOrderBookCase(case_path("pro_rata_exploration/case_fifo_vs_prorata.json"), rep, err));
  CHECK(rep.verdict == Verdict::Diff);
  CHECK(rep.exit_code == 10);
  CHECK(rep.violations.empty());
  CHECK(is_clean_ascii(rep.summary));

  // 8. Pro-Rata equal-split bug -> ProRataFormulaViolation (exit 11)
  REQUIRE(CompareOrderBookCase(case_path("pro_rata_exploration/case_prorata_equal_split_bug.json"), rep, err));
  CHECK(rep.verdict == Verdict::RuleViolation);
  CHECK(rep.exit_code == 11);
  CHECK(is_clean_ascii(rep.summary));

  // 9. Pro-Rata explicit rounding policy -> DIFF (exit 10)
  REQUIRE(CompareOrderBookCase(case_path("pro_rata_exploration/case_prorata_rounding_explicit.json"), rep, err));
  CHECK(rep.verdict == Verdict::Diff);
  CHECK(rep.exit_code == 10);
  CHECK(is_clean_ascii(rep.summary));

  // 10. Pro-Rata missing rounding policy -> preflight error (returns false -> exit 2)
  CHECK_FALSE(CompareOrderBookCase(case_path("pro_rata_exploration/case_prorata_rounding_missing.json"), rep, err));
  CHECK(err.find("RoundingPolicyRequired") != std::string::npos);
}

TEST_CASE("OrderBook reduction writes runnable reduced_case.json + reduced_input.mcap and re-verifies", "[orderbook_recovery]") {
  const auto tmp = make_temp_dir("reduce");
  DiffReport rep;
  std::string err;

  REQUIRE(ReduceOrderBookCase(case_path("four_orders_buyer_swap/case.json"), tmp, rep, err));
  REQUIRE(rep.reduction.has_value());
  CHECK(rep.reduction->reproduced_original);
  CHECK(rep.reduction->reduced_verified);
  CHECK(rep.reduction->reduced_record_count <= rep.reduction->original_record_count);
  CHECK(is_clean_ascii(rep.summary));
  CHECK(std::filesystem::exists(tmp / "reduced_case.json"));
  CHECK(std::filesystem::exists(tmp / "reduced_input.mcap"));

  // Directly re-running CompareOrderBookCase on reduced_case.json must reproduce RULE_VIOLATION!
  DiffReport rerun;
  REQUIRE(CompareOrderBookCase(tmp / "reduced_case.json", rerun, err));
  CHECK(rerun.verdict == Verdict::RuleViolation);

  // Also verify reduction works when baseline & candidate have DIFFERENT read_order (FileOrder vs LogTimeOrder)!
  const auto tmp_reord = tmp / "reordered";
  DiffReport reord_rep;
  REQUIRE(ReduceOrderBookCase(case_path("four_orders_reordered/case.json"), tmp_reord, reord_rep, err));
  REQUIRE(reord_rep.reduction.has_value());
  CHECK(reord_rep.reduction->reproduced_original);
  CHECK(reord_rep.reduction->reduced_verified);
  CHECK(reord_rep.reduction->reduced_record_count == 2);
  CHECK(reord_rep.verdict == Verdict::NotComparable);
  CHECK(is_clean_ascii(reord_rep.summary));

  DiffReport reord_rerun;
  REQUIRE(CompareOrderBookCase(tmp_reord / "reduced_case.json", reord_rerun, err));
  CHECK(reord_rerun.verdict == Verdict::NotComparable);

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}

TEST_CASE("In-process SQLite WAL 100-buy recovery suite passes all durability and idempotency checks", "[orderbook_recovery]") {
  const auto tmp = make_temp_dir("recover");
  RecoverySuiteSummary suite;
  DiffReport rep;
  std::string err;

  REQUIRE(RunOrderBookRecoverySuite(tmp, suite, rep, err));
  CHECK(suite.all_checks_passed);
  CHECK(suite.before_commit_recovered_seq == 100);
  CHECK(suite.after_commit_checkpoint_seq == 100);
  CHECK(suite.after_commit_replayed_suffix == 1);
  CHECK(suite.buyers_1_to_37_exact_order);
  CHECK(suite.resting_38_to_100_exact_order);
  CHECK(suite.retry_after_advance_reused);
  CHECK(suite.payload_conflict_rejected);
  CHECK(suite.before_integrity == "ok");
  CHECK(suite.after_integrity == "ok");
  CHECK(rep.verdict == Verdict::Match);
  CHECK(rep.exit_code == 0);
  CHECK(is_clean_ascii(rep.summary));
  CHECK(std::filesystem::exists(tmp / "recovered_committed.mcap"));
  CHECK(std::filesystem::exists(tmp / "recovery_report.json"));

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}

TEST_CASE("VerdictEngine emits consistent ASCII English recommendations and exploration boundary note", "[orderbook_recovery]") {
  CaseManifest manifest;
  manifest.case_id = "verdict_lang_check";
  manifest.declared_varied_keys = {"rule_version"};

  ExecutionRecord baseline;
  baseline.effective_config.rule_version = "fifo_v1";
  baseline.has_clean_eof_summary = true;

  ExecutionRecord candidate;
  candidate.effective_config.rule_version = "pro_rata_by_resting_v1";
  candidate.has_clean_eof_summary = true;

  OrderBookInvariantsEvaluator evaluator;
  VerdictEngine engine;

  // Rule exploration boundary note + recommendation
  const ReportModel explored = engine.Evaluate(manifest, baseline, candidate, evaluator);
  CHECK(is_clean_ascii(explored.recommended_next_experiment));
  CHECK(is_clean_ascii(explored.exploration_boundary_note));
  CHECK(explored.exploration_boundary_note.find("External-feedback isolation") != std::string::npos);

  // SuspendedNonDeterministic branch
  ExecutionRecord non_det_cand = candidate;
  non_det_cand.repeatability_status = RepeatabilityStatus::Failed;
  VerdictContext non_det_ctx;
  RepeatabilityConflict conflict;
  conflict.run_side = RunSide::Candidate;
  conflict.field_name = "event_kind";
  non_det_ctx.repeatability_conflicts.push_back(conflict);
  const ReportModel non_det = engine.Evaluate(manifest, baseline, non_det_cand, evaluator, non_det_ctx);
  CHECK(non_det.attribution_status == AttributionStatus::SuspendedNonDeterministic);
  CHECK(is_clean_ascii(non_det.recommended_next_experiment));
  CHECK(non_det.recommended_next_experiment.find("repeatability_conflicts") != std::string::npos);

  // InputMismatchAndInsufficientEvidence branch: mismatch on observed slot 1 + missing end marker on slot 2
  ExecutionRecord mismatched_base;
  mismatched_base.has_clean_eof_summary = true;
  OrderCommand cmd_a1;
  cmd_a1.input_pos = 1;
  cmd_a1.biz_seq = 1;
  cmd_a1.order_id = "A";
  OrderCommand cmd_a2;
  cmd_a2.input_pos = 2;
  cmd_a2.biz_seq = 2;
  cmd_a2.order_id = "B";
  mismatched_base.actual_consumed_sequence.push_back(cmd_a1);
  mismatched_base.actual_consumed_sequence.push_back(cmd_a2);
  mismatched_base.end_markers.push_back(CommandEndMarker{1, 1, CommandEndStatus::Completed, 0, "ok"});
  mismatched_base.end_markers.push_back(CommandEndMarker{2, 2, CommandEndStatus::Completed, 0, "ok"});

  ExecutionRecord mismatched_cand;
  mismatched_cand.has_clean_eof_summary = false;
  mismatched_cand.has_truncated_tail = true;
  OrderCommand cmd_b1;
  cmd_b1.input_pos = 1;
  cmd_b1.biz_seq = 2;
  cmd_b1.order_id = "B";
  OrderCommand cmd_b2;
  cmd_b2.input_pos = 2;
  cmd_b2.biz_seq = 1;
  cmd_b2.order_id = "A";
  mismatched_cand.actual_consumed_sequence.push_back(cmd_b1);
  mismatched_cand.actual_consumed_sequence.push_back(cmd_b2);
  mismatched_cand.end_markers.push_back(CommandEndMarker{1, 2, CommandEndStatus::Completed, 0, "ok"});

  const ReportModel combined = engine.Evaluate(manifest, mismatched_base, mismatched_cand, evaluator);
  CHECK(combined.attribution_status == AttributionStatus::InputMismatchAndInsufficientEvidence);
  CHECK(is_clean_ascii(combined.recommended_next_experiment));
  CHECK(combined.recommended_next_experiment.find("CommandEndMarker") != std::string::npos);

  // BothBuildsViolatedInvariant with ProRataFormulaViolation (0 event diff, both sides violate pro-rata)
  const auto tmp = make_temp_dir("both_prorata");
  CaseManifest both_prorata_manifest;
  std::string err;
  REQUIRE(load_case_manifest(
      case_path("pro_rata_exploration/case_prorata_equal_split_bug.json"), both_prorata_manifest, err));
  both_prorata_manifest.case_id = "pro_rata_both_equal_split_bug";
  both_prorata_manifest.input_archive_path =
      PathToUtf8(case_path("pro_rata_exploration/pro_rata_4.mcap"));
  both_prorata_manifest.baseline_spec = both_prorata_manifest.candidate_spec;
  const auto temp_case_path = tmp / "case_both_prorata.json";
  {
    std::ofstream ofs(temp_case_path, std::ios::binary);
    REQUIRE(ofs.is_open());
    ofs << to_json(both_prorata_manifest).dump(2) << "\n";
  }
  DiffReport both_prorata_rep;
  REQUIRE(CompareOrderBookCase(temp_case_path, both_prorata_rep, err));
  CHECK(both_prorata_rep.verdict == Verdict::RuleViolation);
  CHECK(both_prorata_rep.exit_code == 11);
  CHECK(both_prorata_rep.total_field_diffs == 0);
  CHECK(both_prorata_rep.violations.size() >= 2);
  CHECK(both_prorata_rep.metadata.value("orderbook_attribution_status", "") ==
        "BothBuildsViolatedInvariant");
  CHECK(is_clean_ascii(both_prorata_rep.summary));
  CHECK(both_prorata_rep.summary.find("ProRataFormulaViolation") != std::string::npos);
  CHECK(both_prorata_rep.summary.find("resting-quantity") != std::string::npos);

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}
