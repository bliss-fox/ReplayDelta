#include "replaydelta/recovery/recovery_suite.hpp"

#include "replaydelta/adapters/orderbook/orderbook_invariants.hpp"
#include "replaydelta/adapters/orderbook/orderbook_runner.hpp"
#include "replaydelta/adapters/orderbook/verdict_engine.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"
#include "replaydelta/recovery/recovery_coordinator.hpp"

#include <nlohmann/json.hpp>

#include <fstream>
#include <iomanip>
#include <sstream>
#include <system_error>

#ifndef REPLAYDELTA_GIT_COMMIT
#define REPLAYDELTA_GIT_COMMIT "unknown"
#endif

#ifndef REPLAYDELTA_BUILD_CONFIG
#define REPLAYDELTA_BUILD_CONFIG "unknown"
#endif

namespace replaydelta::recovery {

namespace {

using namespace replaydelta::adapters::orderbook;

OrderCommand make_equal_price_buy(uint64_t idx) {
  std::ostringstream oss;
  oss << "B" << std::setw(3) << std::setfill('0') << idx;
  OrderCommand cmd;
  cmd.input_pos = idx;
  cmd.biz_seq = idx;
  cmd.cmd_type = CommandType::NewLimit;
  cmd.order_id = oss.str();
  cmd.side = OrderSide::Buy;
  cmd.price_ticks = 100;
  cmd.qty_lots = 1;
  cmd.raw_log_ns = idx * 1000;
  cmd.raw_mcap_seq = static_cast<uint32_t>(idx);
  cmd.raw_locator = "recovery_seed#seq=" + std::to_string(idx);
  return cmd;
}

OrderCommand make_sell_37(int64_t qty = 37) {
  OrderCommand cmd;
  cmd.input_pos = 101;
  cmd.biz_seq = 101;
  cmd.cmd_type = CommandType::NewLimit;
  cmd.order_id = "S_37";
  cmd.side = OrderSide::Sell;
  cmd.price_ticks = 100;
  cmd.qty_lots = qty;
  cmd.raw_log_ns = 101000;
  cmd.raw_mcap_seq = 101;
  cmd.raw_locator = "recovery_sell#seq=101";
  return cmd;
}

OrderCommand make_post_buy_101() {
  OrderCommand cmd;
  cmd.input_pos = 102;
  cmd.biz_seq = 102;
  cmd.cmd_type = CommandType::NewLimit;
  cmd.order_id = "B101";
  cmd.side = OrderSide::Buy;
  cmd.price_ticks = 100;
  cmd.qty_lots = 1;
  cmd.raw_log_ns = 102000;
  cmd.raw_mcap_seq = 102;
  cmd.raw_locator = "recovery_post#seq=102";
  return cmd;
}

OrderCommand make_post_sell_3() {
  OrderCommand cmd;
  cmd.input_pos = 103;
  cmd.biz_seq = 103;
  cmd.cmd_type = CommandType::NewLimit;
  cmd.order_id = "S_POST";
  cmd.side = OrderSide::Sell;
  cmd.price_ticks = 100;
  cmd.qty_lots = 3;
  cmd.raw_log_ns = 103000;
  cmd.raw_mcap_seq = 103;
  cmd.raw_locator = "recovery_post#seq=103";
  return cmd;
}

void remove_sqlite_files(const std::filesystem::path& db_path) {
  std::error_code ec;
  const std::string base = replaydelta::core::PathToUtf8(db_path);
  std::filesystem::remove(db_path, ec);
  std::filesystem::remove(replaydelta::core::PathFromUtf8(base + "-wal"), ec);
  std::filesystem::remove(replaydelta::core::PathFromUtf8(base + "-shm"), ec);
}

bool seed_100_buys_and_checkpoint(const std::filesystem::path& db_path, std::string& error) {
  RecoveryCoordinator seeder;
  RecoverySummary sum;
  if (!seeder.OpenAndRecover(db_path, sum, error)) {
    return false;
  }
  for (uint64_t k = 1; k <= 100; ++k) {
    const SubmitOutcome o =
        seeder.SubmitCommand("REQ_B_" + std::to_string(k), make_equal_price_buy(k), RunSide::Candidate);
    if (o.status != SubmitStatus::Committed) {
      error = "Seed buy #" + std::to_string(k) + " failed: " + o.error_message;
      return false;
    }
  }
  uint64_t cp_seq = 0;
  if (!seeder.TakeCheckpoint(cp_seq, error) || cp_seq != 100) {
    if (error.empty()) error = "Expected checkpoint at seq=100, got " + std::to_string(cp_seq);
    return false;
  }
  return true;
}

BuildMetadata make_recovery_build_meta(const SideConfig& cfg) {
  BuildMetadata meta;
  meta.engine_id = cfg.engine_id;
  meta.rule_version = cfg.rule_version;
  meta.git_commit = REPLAYDELTA_GIT_COMMIT;
  meta.compiler_ver = replaydelta::core::DetectCompilerVersion();
  meta.cpp_std = "C++20";
  meta.build_config = REPLAYDELTA_BUILD_CONFIG;
  return meta;
}

ExecutionRecord run_uninterrupted_baseline(const CaseManifest& manifest,
                                           const SideConfig& cfg,
                                           const std::vector<OrderCommand>& cmds) {
  ExecutionRecord rec;
  rec.schema_version = std::string(kExecSchemaVersion);
  rec.case_id = manifest.case_id;
  rec.input_sha256 = manifest.input_sha256;
  rec.build_info = make_recovery_build_meta(cfg);
  rec.effective_config = cfg;
  rec.mcap_read_ok = true;

  ReferenceBookAdapter adapter(cfg.fault_profile, cfg.rule_version, cfg.pro_rata_rounding_policy);
  uint64_t last_pos = 0;
  for (size_t i = 0; i < cmds.size(); ++i) {
    OrderCommand cmd = cmds[i];
    cmd.input_pos = static_cast<uint64_t>(i + 1);
    last_pos = cmd.input_pos;
    rec.actual_consumed_sequence.push_back(cmd);

    OrderBookStepResult step = adapter.ApplyCommand(cmd, RunSide::Baseline);
    for (const auto& ev : step.events) {
      rec.events.push_back(ev);
    }
    CommandEndMarker marker;
    marker.input_pos = cmd.input_pos;
    marker.biz_seq = cmd.biz_seq;
    marker.end_status = step.end_status;
    marker.emitted_event_count = static_cast<uint32_t>(step.events.size());
    marker.source_read_status = "ok";
    rec.end_markers.push_back(std::move(marker));
  }

  StateSample final_sample = adapter.CaptureStateSample(
      SamplePoint::EndOfRun, last_pos, VisibilityScope::FullQueueOrder);
  rec.order_reported_active_qty = final_sample.reported_active_qty_by_order;
  rec.order_raw_open_qty = final_sample.raw_open_qty_by_order;
  rec.state_samples.push_back(std::move(final_sample));
  rec.has_clean_eof_summary = true;
  return rec;
}

} // namespace

bool RunOrderBookRecoverySuite(const std::filesystem::path& out_dir,
                               RecoverySuiteSummary& out_suite,
                               replaydelta::core::DiffReport& out_report,
                               std::string& error) {
  out_suite = RecoverySuiteSummary{};
  out_suite.sqlite_lib_version = JournalStore::SqliteLibVersion();

  std::error_code ec;
  std::filesystem::create_directories(out_dir, ec);
  if (ec) {
    error = "Failed creating recovery output directory: " + ec.message();
    return false;
  }

  // Scenario A: Pre-commit abort (RAII rollback + fencing -> reopen fresh coordinator -> retry S_37)
  const std::filesystem::path db_before = out_dir / "hundred_before.db";
  remove_sqlite_files(db_before);
  if (!seed_100_buys_and_checkpoint(db_before, error)) {
    return false;
  }
  {
    RecoveryCoordinator crashing;
    RecoverySummary s;
    if (!crashing.OpenAndRecover(db_before, s, error)) {
      return false;
    }
    SubmitHooks hooks;
    hooks.force_commit_failure = true;
    const SubmitOutcome aborted = crashing.SubmitCommand("S_37", make_sell_37(37), RunSide::Candidate, hooks);
    if (aborted.status != SubmitStatus::CommitFailedRetryable || !crashing.IsFenced()) {
      error = "Expected CommitFailedRetryable and fenced state on pre-commit failure";
      return false;
    }
  }
  RecoveryCoordinator coord_before;
  RecoverySummary sum_before;
  if (!coord_before.OpenAndRecover(db_before, sum_before, error)) {
    return false;
  }
  const SubmitOutcome retry_before = coord_before.SubmitCommand("S_37", make_sell_37(37), RunSide::Candidate);
  if (!coord_before.CheckStoreIntegrity(out_suite.before_integrity, error)) {
    return false;
  }
  out_suite.before_commit_recovered_seq = sum_before.last_committed_seq;

  // Scenario B: Post-commit lost receipt (commit S_37 to WAL -> drop instance -> reopen fresh coordinator ->
  // retry #1 reused -> verify B001..B037 filled & B038..B100 resting -> advance book -> retry #2 reused ->
  // mutated payload conflict rejected -> compare committed execution vs uninterrupted baseline)
  const std::filesystem::path db_after = out_dir / "hundred_after.db";
  remove_sqlite_files(db_after);
  if (!seed_100_buys_and_checkpoint(db_after, error)) {
    return false;
  }
  {
    RecoveryCoordinator lost_receipt;
    RecoverySummary s;
    if (!lost_receipt.OpenAndRecover(db_after, s, error)) {
      return false;
    }
    const SubmitOutcome committed = lost_receipt.SubmitCommand("S_37", make_sell_37(37), RunSide::Candidate);
    if (committed.status != SubmitStatus::Committed || committed.seq != 101) {
      error = "Expected Committed seq=101 before lost-receipt drop";
      return false;
    }
    // Coordinator goes out of scope here, closing SQLite handle without delivering receipt to caller.
  }

  RecoveryCoordinator coord_after;
  RecoverySummary sum_after;
  if (!coord_after.OpenAndRecover(db_after, sum_after, error)) {
    return false;
  }
  out_suite.after_commit_checkpoint_seq = sum_after.restored_checkpoint_seq;
  out_suite.after_commit_replayed_suffix = sum_after.replayed_suffix_events;

  const SubmitOutcome retry1_after = coord_after.SubmitCommand("S_37", make_sell_37(37), RunSide::Candidate);
  const StateSample sample_after_retry1 = coord_after.Adapter().CaptureStateSample(
      SamplePoint::AfterCommand, coord_after.LastCommittedSeq(), VisibilityScope::FullQueueOrder);

  const SubmitOutcome post_b101 = coord_after.SubmitCommand("REQ_B101", make_post_buy_101(), RunSide::Candidate);
  const SubmitOutcome post_s3 = coord_after.SubmitCommand("REQ_S_POST", make_post_sell_3(), RunSide::Candidate);
  const SubmitOutcome retry2_after = coord_after.SubmitCommand("S_37", make_sell_37(37), RunSide::Candidate);
  const SubmitOutcome conflict_after = coord_after.SubmitCommand("S_37", make_sell_37(38), RunSide::Candidate);

  if (!coord_after.CheckStoreIntegrity(out_suite.after_integrity, error)) {
    return false;
  }

  // Export committed journal to MCAP and compare against uninterrupted run.
  const std::filesystem::path exported_mcap = out_dir / "recovered_committed.mcap";
  if (!coord_after.ExportCommittedToMcap(exported_mcap, "rd/orders", error)) {
    return false;
  }
  const auto mcap_sha = replaydelta::core::sha256_file_hex(exported_mcap, error);
  if (!mcap_sha.has_value()) {
    return false;
  }

  SideConfig cfg;
  cfg.engine_id = "reference_book";
  cfg.rule_version = "price_time_fifo_v1";
  cfg.read_order = ReadOrder::BizSeqOrder;
  cfg.sample_full_queue = true;

  CaseManifest manifest;
  manifest.schema_version = std::string(kCaseSchemaVersion);
  manifest.case_id = "orderbook_sqlite_wal_recovery_100_buys";
  manifest.description = "100 equal-price buys -> checkpoint -> sell 37 crash/recover/retry vs uninterrupted baseline";
  manifest.initial_state_kind = InitialStateKind::EmptyBook;
  manifest.input_archive_path = "recovered_committed.mcap";
  manifest.input_sha256 = *mcap_sha;
  manifest.input_channel = "rd/orders";
  manifest.input_codec = InputCodec::RdOrderMcapV1;
  manifest.baseline_spec = cfg;
  manifest.candidate_spec = cfg;

  std::vector<OrderCommand> full_seq;
  full_seq.reserve(103);
  for (uint64_t k = 1; k <= 100; ++k) full_seq.push_back(make_equal_price_buy(k));
  full_seq.push_back(make_sell_37(37));
  full_seq.push_back(make_post_buy_101());
  full_seq.push_back(make_post_sell_3());

  const ExecutionRecord uninterrupted_rec = run_uninterrupted_baseline(manifest, cfg, full_seq);
  ExecutionRecord recovered_rec;
  if (!coord_after.ExportCommittedExecutionRecord(
          manifest.case_id, *mcap_sha, make_recovery_build_meta(cfg),
          cfg, RunSide::Candidate, recovered_rec, error)) {
    return false;
  }

  OrderBookInvariantsEvaluator evaluator;
  VerdictEngine verdict_engine;
  const ReportModel ob_report = verdict_engine.Evaluate(
      manifest, uninterrupted_rec, recovered_rec, evaluator);

  // Verify exact FIFO ordering on B001..B037 and resting B038..B100.
  bool buyers_ok = (retry1_after.step_result.events.size() == 37);
  for (size_t i = 0; buyers_ok && i < 37; ++i) {
    std::ostringstream exp_id;
    exp_id << "B" << std::setw(3) << std::setfill('0') << (i + 1);
    if (retry1_after.step_result.events[i].counterparty_order_id != exp_id.str() ||
        retry1_after.step_result.events[i].qty_lots != 1) {
      buyers_ok = false;
    }
  }
  bool resting_ok = (sample_after_retry1.bid_queue_levels.size() == 1 &&
                     sample_after_retry1.bid_queue_levels[0].orders.size() == 63);
  for (size_t i = 0; resting_ok && i < 63; ++i) {
    std::ostringstream exp_id;
    exp_id << "B" << std::setw(3) << std::setfill('0') << (i + 38);
    const auto& entry = sample_after_retry1.bid_queue_levels[0].orders[i];
    if (entry.order_id != exp_id.str() || entry.active_qty != 1) {
      resting_ok = false;
    }
  }

  out_suite.buyers_1_to_37_exact_order = buyers_ok;
  out_suite.resting_38_to_100_exact_order = resting_ok;
  out_suite.retry_after_advance_reused =
      (retry2_after.status == SubmitStatus::ReusedExisting && retry2_after.reused &&
       retry2_after.seq == 101 && retry2_after.step_result == retry1_after.step_result);
  out_suite.payload_conflict_rejected = (conflict_after.status == SubmitStatus::PayloadConflict);

  out_suite.all_checks_passed =
      (sum_before.last_committed_seq == 100) &&
      (retry_before.status == SubmitStatus::Committed && retry_before.seq == 101 &&
       retry_before.step_result.events.size() == 37) &&
      (sum_after.restored_checkpoint_seq == 100 && sum_after.replayed_suffix_events == 1 &&
       sum_after.last_committed_seq == 101) &&
      (retry1_after.status == SubmitStatus::ReusedExisting && retry1_after.reused &&
       retry1_after.seq == 101) &&
      (post_b101.status == SubmitStatus::Committed && post_s3.status == SubmitStatus::Committed) &&
      out_suite.retry_after_advance_reused &&
      out_suite.payload_conflict_rejected &&
      out_suite.buyers_1_to_37_exact_order &&
      out_suite.resting_38_to_100_exact_order &&
      (out_suite.before_integrity == "ok" && out_suite.after_integrity == "ok") &&
      (ob_report.attribution_status == AttributionStatus::ComparableMatch);

  out_report = BridgeOrderBookReport(ob_report, "orderbook-recover");
  out_report.baseline_label = "uninterrupted reference_book (103 cmds)";
  out_report.candidate_label = "SQLite WAL recovered reference_book (sqlite " + out_suite.sqlite_lib_version + ")";
  if (!out_suite.all_checks_passed && out_report.verdict == replaydelta::core::Verdict::Match) {
    out_report.verdict = replaydelta::core::Verdict::RuleViolation;
    out_report.exit_code = replaydelta::core::verdict_exit_code(out_report.verdict);
  }
  out_report.metadata["recovery"] = nlohmann::json{
      {"sqlite_lib_version", out_suite.sqlite_lib_version},
      {"all_checks_passed", out_suite.all_checks_passed},
      {"before_commit_recovered_seq", out_suite.before_commit_recovered_seq},
      {"after_commit_checkpoint_seq", out_suite.after_commit_checkpoint_seq},
      {"after_commit_replayed_suffix", out_suite.after_commit_replayed_suffix},
      {"buyers_1_to_37_exact_order", out_suite.buyers_1_to_37_exact_order},
      {"resting_38_to_100_exact_order", out_suite.resting_38_to_100_exact_order},
      {"retry_after_advance_reused", out_suite.retry_after_advance_reused},
      {"payload_conflict_rejected", out_suite.payload_conflict_rejected},
      {"before_integrity", out_suite.before_integrity},
      {"after_integrity", out_suite.after_integrity}};

  // Write concise recovery_report.json alongside unified report.json.
  const std::filesystem::path rec_json_path = out_dir / "recovery_report.json";
  std::ofstream out(rec_json_path, std::ios::binary | std::ios::trunc);
  if (!out) {
    error = "Failed opening recovery_report.json for write";
    return false;
  }
  const std::string body = out_report.metadata["recovery"].dump(2) + "\n";
  out.write(body.data(), static_cast<std::streamsize>(body.size()));
  if (!out.good()) {
    error = "Failed writing recovery_report.json";
    return false;
  }

  return true;
}

} // namespace replaydelta::recovery
