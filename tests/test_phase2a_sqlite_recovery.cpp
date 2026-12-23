#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include "replaydelta/adapters/orderbook/orderbook_invariants.hpp"
#include "replaydelta/adapters/orderbook/reference_adapter.hpp"
#include "replaydelta/core/pipeline/verdict_engine.hpp"
#include "replaydelta/recovery/journal_store.hpp"
#include "replaydelta/recovery/recovery_coordinator.hpp"

#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

using namespace replaydelta::core;
using namespace replaydelta::adapters::orderbook;
using namespace replaydelta::recovery;
using namespace replaydelta::tests;

namespace {

OrderCommand make_buy(uint64_t seq, std::string id, int64_t px, int64_t qty, uint64_t log_ns = 1000) {
  OrderCommand c;
  c.input_pos = seq;
  c.biz_seq = seq;
  c.order_id = std::move(id);
  c.cmd_type = CommandType::NewLimit;
  c.side = OrderSide::Buy;
  c.price_ticks = px;
  c.qty_lots = qty;
  c.raw_log_ns = log_ns;
  c.raw_mcap_seq = static_cast<uint32_t>(seq);
  return c;
}

OrderCommand make_sell(uint64_t seq, std::string id, int64_t px, int64_t qty, uint64_t log_ns = 2000) {
  OrderCommand c;
  c.input_pos = seq;
  c.biz_seq = seq;
  c.order_id = std::move(id);
  c.cmd_type = CommandType::NewLimit;
  c.side = OrderSide::Sell;
  c.price_ticks = px;
  c.qty_lots = qty;
  c.raw_log_ns = log_ns;
  c.raw_mcap_seq = static_cast<uint32_t>(seq);
  return c;
}

} // namespace

TEST_CASE("Phase 2A: static SQLite 3.50.4 WAL+FULL store, fencing, and checkpoint compatibility",
          "[phase2a]") {
  REQUIRE(JournalStore::SqliteLibVersion() == "3.50.4");

  TempDir tmp("rd_p2a_unit_");
  const auto db_path = tmp.child("journal.db");

  // 1. Open, submit, simulate commit failure -> fencing -> recover -> retry succeeds.
  {
    RecoveryCoordinator coord("reference_book_v2", "price_time_fifo_v1");
    RecoverySummary sum;
    std::string err;
    REQUIRE(coord.OpenAndRecover(db_path, sum, err));
    REQUIRE(sum.sqlite_lib_version == "3.50.4");
    REQUIRE_FALSE(coord.IsFenced());

    const auto r1 = coord.SubmitCommand("REQ_A", make_buy(1, "A", 100, 10));
    REQUIRE(r1.status == SubmitStatus::Committed);
    REQUIRE(r1.seq == 1);

    // Inject COMMIT failure after in-memory mutation -> must fence and return CommitFailedRetryable.
    SubmitHooks fail_hooks;
    fail_hooks.force_commit_failure = true;
    const auto r_fail = coord.SubmitCommand("REQ_B", make_buy(2, "B", 100, 10), RunSide::Baseline, fail_hooks);
    REQUIRE(r_fail.status == SubmitStatus::CommitFailedRetryable);
    REQUIRE(coord.IsFenced());

    // While fenced, both new requests AND retries must be rejected immediately.
    const auto r_blocked_new = coord.SubmitCommand("REQ_C", make_buy(3, "C", 100, 10));
    REQUIRE(r_blocked_new.status == SubmitStatus::FencedRecoveryRequired);
    const auto r_blocked_retry = coord.SubmitCommand("REQ_A", make_buy(1, "A", 100, 10));
    REQUIRE(r_blocked_retry.status == SubmitStatus::FencedRecoveryRequired);

    // RecoverFromStore rebuilds clean state from committed SQLite (only A committed) and un-fences.
    REQUIRE(coord.RecoverFromStore(sum, err));
    REQUIRE_FALSE(coord.IsFenced());
    REQUIRE(sum.last_committed_seq == 1);

    // Now REQ_B commits cleanly at seq=2, and retrying REQ_B reuses existing without mutating book.
    const auto r_b_ok = coord.SubmitCommand("REQ_B", make_buy(2, "B", 100, 10));
    REQUIRE(r_b_ok.status == SubmitStatus::Committed);
    REQUIRE(r_b_ok.seq == 2);

    const auto r_b_reuse = coord.SubmitCommand("REQ_B", make_buy(2, "B", 100, 10));
    REQUIRE(r_b_reuse.status == SubmitStatus::ReusedExisting);
    REQUIRE(r_b_reuse.reused);
    REQUIRE(r_b_reuse.seq == 2);

    // Same request_key with modified payload triggers PayloadConflict.
    const auto r_b_conflict = coord.SubmitCommand("REQ_B", make_buy(2, "B", 100, 11));
    REQUIRE(r_b_conflict.status == SubmitStatus::PayloadConflict);

    uint64_t cp_seq = 0;
    REQUIRE(coord.TakeCheckpoint(cp_seq, err));
    REQUIRE(cp_seq == 2);

    std::string ic;
    REQUIRE(coord.CheckStoreIntegrity(ic, err));
    REQUIRE(ic == "ok");
  }

  // 2. Incompatible engine_version or rule_version MUST reject recovery cleanly.
  {
    RecoveryCoordinator wrong_engine("different_engine_v9", "price_time_fifo_v1");
    RecoverySummary sum;
    std::string err;
    REQUIRE_FALSE(wrong_engine.OpenAndRecover(db_path, sum, err));
    REQUIRE(err.find("SnapshotIncompatible") != std::string::npos);
    REQUIRE(wrong_engine.IsFenced());
  }
  {
    RecoveryCoordinator wrong_rule("reference_book_v2", "pro_rata_by_resting_v1");
    RecoverySummary sum;
    std::string err;
    REQUIRE_FALSE(wrong_rule.OpenAndRecover(db_path, sum, err));
    REQUIRE(err.find("SnapshotIncompatible") != std::string::npos);
    REQUIRE(wrong_rule.IsFenced());
  }
}

TEST_CASE("Phase 2A: snapshot corruption queue-reversal counterexample detected despite empty final book",
          "[phase2a]") {
  TempDir tmp("rd_p2a_corrupt_");
  const auto db_base = tmp.child("base.db");
  const auto db_cand = tmp.child("cand.db");

  SideConfig cfg;
  cfg.engine_id = "reference_book";
  cfg.rule_version = "price_time_fifo_v1";
  cfg.read_order = ReadOrder::BizSeqOrder;
  cfg.sample_full_queue = true;

  CaseManifest manifest;
  manifest.schema_version = std::string(kCaseSchemaVersion);
  manifest.case_id = "phase2a_snapshot_queue_reversal";
  manifest.input_sha256 = std::string(64, 'a');
  manifest.baseline_spec = cfg;
  manifest.candidate_spec = cfg;

  // Baseline: uninterrupted A, B, S1, S2.
  ExecutionRecord base_rec;
  {
    RecoveryCoordinator base_coord;
    RecoverySummary sum;
    std::string err;
    REQUIRE(base_coord.OpenAndRecover(db_base, sum, err));
    REQUIRE(base_coord.SubmitCommand("A", make_buy(1, "A", 100, 10), RunSide::Baseline).status == SubmitStatus::Committed);
    REQUIRE(base_coord.SubmitCommand("B", make_buy(2, "B", 100, 10), RunSide::Baseline).status == SubmitStatus::Committed);
    REQUIRE(base_coord.SubmitCommand("S1", make_sell(3, "S1", 100, 10), RunSide::Baseline).status == SubmitStatus::Committed);
    REQUIRE(base_coord.SubmitCommand("S2", make_sell(4, "S2", 100, 10), RunSide::Baseline).status == SubmitStatus::Committed);
    REQUIRE(base_coord.ExportCommittedExecutionRecord(
        manifest.case_id, manifest.input_sha256, make_test_build_info("reference_book"),
        cfg, RunSide::Baseline, base_rec, err));
  }

  // Candidate: A, B -> checkpoint -> restore with corrupt-snapshot-swap-first-two-buyers -> S1, S2.
  {
    RecoveryCoordinator writer;
    RecoverySummary sum;
    std::string err;
    REQUIRE(writer.OpenAndRecover(db_cand, sum, err));
    REQUIRE(writer.SubmitCommand("A", make_buy(1, "A", 100, 10), RunSide::Candidate).status == SubmitStatus::Committed);
    REQUIRE(writer.SubmitCommand("B", make_buy(2, "B", 100, 10), RunSide::Candidate).status == SubmitStatus::Committed);
    uint64_t cp = 0;
    REQUIRE(writer.TakeCheckpoint(cp, err));
    REQUIRE(cp == 2);
  }

  ExecutionRecord cand_rec;
  {
    RecoveryCoordinator corrupt_coord(
        "reference_book_v2", "price_time_fifo_v1", "corrupt-snapshot-swap-first-two-buyers");
    RecoverySummary sum;
    std::string err;
    REQUIRE(corrupt_coord.OpenAndRecover(db_cand, sum, err));
    REQUIRE(sum.restored_checkpoint_seq == 2);
    REQUIRE(corrupt_coord.SubmitCommand("S1", make_sell(3, "S1", 100, 10), RunSide::Candidate).status == SubmitStatus::Committed);
    REQUIRE(corrupt_coord.SubmitCommand("S2", make_sell(4, "S2", 100, 10), RunSide::Candidate).status == SubmitStatus::Committed);
    REQUIRE(corrupt_coord.ExportCommittedExecutionRecord(
        manifest.case_id, manifest.input_sha256, make_test_build_info("reference_book"),
        cfg, RunSide::Candidate, cand_rec, err));
  }

  OrderBookInvariantsEvaluator evaluator;
  VerdictEngine engine;
  const ReportModel rep = engine.Evaluate(manifest, base_rec, cand_rec, evaluator);
  REQUIRE(rep.comparability_verdict == ComparabilityVerdict::Comparable);
  REQUIRE(rep.attribution_status == AttributionStatus::ComparableDivergence);
  REQUIRE(rep.queue_order_comparison_status == QueueOrderComparisonStatus::Matched); // Both empty after S2!
  REQUIRE(rep.first_observable_diff.has_value());
  REQUIRE(rep.first_observable_diff->input_pos == 3);
  REQUIRE(rep.first_observable_diff->field_name == "counterparty_order_id");
  REQUIRE(rep.first_observable_diff->baseline_value == "A");
  REQUIRE(rep.first_observable_diff->candidate_value == "B");
  REQUIRE_FALSE(rep.candidate_violations.empty());
  REQUIRE(rep.candidate_violations.front().kind == InvariantViolationKind::FifoPriorityViolation);
}

TEST_CASE("Phase 2A: 100 equal-price buy orders full subprocess recovery acceptance via CLI",
          "[phase2a]") {
  TempDir tmp("rd_p2a_100buys_");
  const auto out_dir = tmp.child("recovery_demo_out");
  const CliRunResult res = run_cli({"recovery-demo", "--out-dir", out_dir.string()});
  INFO("stdout: " << res.stdout_text);
  INFO("stderr: " << res.stderr_text);
  REQUIRE(res.exit_code == 0);

  const auto report_json_path = out_dir / "recovery_demo_report.json";
  const auto report_md_path = out_dir / "recovery_demo_report.md";
  const auto mcap_path = out_dir / "recovered_committed.mcap";
  REQUIRE(std::filesystem::exists(report_json_path));
  REQUIRE(std::filesystem::exists(report_md_path));
  REQUIRE(std::filesystem::exists(mcap_path));

  const auto j = read_json_file(report_json_path);
  REQUIRE(j["sqlite_lib_version"] == "3.50.4");
  REQUIRE(j["all_acceptance_checks_passed"] == true);
  REQUIRE(j["crash_before_commit"]["subprocess_exit_code"] == 41);
  REQUIRE(j["crash_before_commit"]["recovered_last_seq"] == 100);
  REQUIRE(j["crash_before_commit"]["retry_trades"] == 37);
  REQUIRE(j["crash_before_commit"]["integrity_check"] == "ok");

  REQUIRE(j["crash_after_commit_before_receipt"]["subprocess_exit_code"] == 42);
  REQUIRE(j["crash_after_commit_before_receipt"]["restored_checkpoint_seq"] == 100);
  REQUIRE(j["crash_after_commit_before_receipt"]["replayed_suffix_events"] == 1);
  REQUIRE(j["crash_after_commit_before_receipt"]["retry1_status"] == "ReusedExisting");
  REQUIRE(j["crash_after_commit_before_receipt"]["buyers_1_to_37_exact_order"] == true);
  REQUIRE(j["crash_after_commit_before_receipt"]["resting_38_to_100_exact_order"] == true);
  REQUIRE(j["crash_after_commit_before_receipt"]["retry2_after_state_advance_status"] == "ReusedExisting");
  REQUIRE(j["crash_after_commit_before_receipt"]["retry2_zero_new_trades"] == true);
  REQUIRE(j["crash_after_commit_before_receipt"]["payload_conflict_status"] == "PayloadConflict");
  REQUIRE(j["crash_after_commit_before_receipt"]["integrity_check"] == "ok");

  REQUIRE(j["uninterrupted_comparison"]["attribution_status"] == "ComparableMatch");
  REQUIRE(j["uninterrupted_comparison"]["exit_code"] == 0);
  REQUIRE(j["uninterrupted_comparison"]["baseline_violations"] == 0);
  REQUIRE(j["uninterrupted_comparison"]["candidate_violations"] == 0);

  REQUIRE(j["dual_path_performance_separate"]["in_memory_only"]["commands"] == 103);
  REQUIRE(j["dual_path_performance_separate"]["recoverable_wal_full"]["commands"] == 103);
}
