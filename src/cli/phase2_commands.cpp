#include "phase2_commands.hpp"
#include "process_runner.hpp"

#include "replaydelta/adapters/orderbook/liquibook_adapter.hpp"
#include "replaydelta/adapters/orderbook/orderbook_invariants.hpp"
#include "replaydelta/adapters/orderbook/reference_adapter.hpp"
#include "replaydelta/core/analysis/case_reducer.hpp"
#include "replaydelta/core/analysis/chunk_digest.hpp"
#include "replaydelta/core/model/json_codecs.hpp"
#include "replaydelta/core/model/types.hpp"
#include "replaydelta/core/pipeline/execution_stream.hpp"
#include "replaydelta/core/pipeline/verdict_engine.hpp"
#include "replaydelta/core/report/report_json_serializer.hpp"
#include "replaydelta/core/report/report_markdown_renderer.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"
#include "replaydelta/io/mcap/mcap_archive_reader.hpp"
#include "replaydelta/recovery/recovery_coordinator.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <vector>

#ifndef REPLAYDELTA_GIT_COMMIT
#define REPLAYDELTA_GIT_COMMIT "unknown"
#endif

#ifndef REPLAYDELTA_BUILD_CONFIG
#define REPLAYDELTA_BUILD_CONFIG "unknown"
#endif

namespace replaydelta::cli {
namespace {

using namespace replaydelta::core;
using namespace replaydelta::core::analysis;
using namespace replaydelta::adapters::orderbook;
using namespace replaydelta::recovery;

bool parse_u64(std::string_view s, uint64_t& out) {
  if (s.empty()) return false;
  uint64_t val = 0;
  const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), val);
  if (ec != std::errc{} || ptr != s.data() + s.size()) return false;
  out = val;
  return true;
}

bool ensure_dir(const std::filesystem::path& dir, std::string& error) {
  std::error_code ec;
  if (dir.empty()) return true;
  if (std::filesystem::exists(dir, ec)) {
    if (!std::filesystem::is_directory(dir, ec)) {
      error = "Output path exists and is not a directory: " + PathToUtf8(dir);
      return false;
    }
    return true;
  }
  if (!std::filesystem::create_directories(dir, ec) && ec) {
    error = "Failed to create directory: " + ec.message();
    return false;
  }
  return true;
}

bool write_text_file(const std::filesystem::path& path, const std::string& text, std::string& error) {
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) {
    error = "Failed to open file for writing: " + PathToUtf8(path);
    return false;
  }
  ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
  ofs.flush();
  if (!ofs.good()) {
    error = "Failed writing file: " + PathToUtf8(path);
    return false;
  }
  return true;
}

OrderCommand make_equal_price_buy(uint64_t idx) {
  std::ostringstream id;
  id << "B" << std::setw(3) << std::setfill('0') << idx;
  OrderCommand cmd;
  cmd.input_pos = idx;
  cmd.biz_seq = idx;
  cmd.order_id = id.str();
  cmd.cmd_type = CommandType::NewLimit;
  cmd.side = OrderSide::Buy;
  cmd.price_ticks = 100;
  cmd.qty_lots = 1;
  cmd.raw_log_ns = 1000; // Identical timestamp for all 100 buys per design spec.
  cmd.raw_mcap_seq = static_cast<uint32_t>(idx);
  cmd.raw_locator = "hundred_buys#biz_seq=" + std::to_string(idx);
  return cmd;
}

OrderCommand make_sell_37(int64_t qty = 37) {
  OrderCommand cmd;
  cmd.input_pos = 101;
  cmd.biz_seq = 101;
  cmd.order_id = "S_37";
  cmd.cmd_type = CommandType::NewLimit;
  cmd.side = OrderSide::Sell;
  cmd.price_ticks = 100;
  cmd.qty_lots = qty;
  cmd.raw_log_ns = 2000;
  cmd.raw_mcap_seq = 101;
  cmd.raw_locator = "hundred_buys#biz_seq=101";
  return cmd;
}

OrderCommand make_post_buy_101() {
  OrderCommand cmd;
  cmd.input_pos = 102;
  cmd.biz_seq = 102;
  cmd.order_id = "B101";
  cmd.cmd_type = CommandType::NewLimit;
  cmd.side = OrderSide::Buy;
  cmd.price_ticks = 100;
  cmd.qty_lots = 5;
  cmd.raw_log_ns = 3000;
  cmd.raw_mcap_seq = 102;
  cmd.raw_locator = "hundred_buys#biz_seq=102";
  return cmd;
}

OrderCommand make_post_sell_3() {
  OrderCommand cmd;
  cmd.input_pos = 103;
  cmd.biz_seq = 103;
  cmd.order_id = "S_post";
  cmd.cmd_type = CommandType::NewLimit;
  cmd.side = OrderSide::Sell;
  cmd.price_ticks = 100;
  cmd.qty_lots = 3;
  cmd.raw_log_ns = 4000;
  cmd.raw_mcap_seq = 103;
  cmd.raw_locator = "hundred_buys#biz_seq=103";
  return cmd;
}

struct LatencyStats {
  size_t count{0};
  double total_ms{0.0};
  double ops_per_sec{0.0};
  double p50_us{0.0};
  double p99_us{0.0};
};

LatencyStats compute_latency_stats(std::vector<double> samples_us, double total_ms) {
  LatencyStats st;
  st.count = samples_us.size();
  st.total_ms = total_ms;
  st.ops_per_sec = total_ms > 0.0 ? (static_cast<double>(st.count) * 1000.0 / total_ms) : 0.0;
  if (!samples_us.empty()) {
    std::sort(samples_us.begin(), samples_us.end());
    st.p50_us = samples_us[samples_us.size() / 2];
    const size_t p99_idx = std::min(samples_us.size() - 1, (samples_us.size() * 99) / 100);
    st.p99_us = samples_us[p99_idx];
  }
  return st;
}

BuildMetadata make_phase2_build_meta(const SideConfig& cfg) {
  BuildMetadata m;
  m.git_commit = REPLAYDELTA_GIT_COMMIT;
  m.build_config = REPLAYDELTA_BUILD_CONFIG;
  m.compiler_ver = replaydelta::core::DetectCompilerVersion();
  m.cpp_std = std::to_string(__cplusplus);
  m.engine_id = cfg.engine_id;
  m.rule_version = cfg.rule_version;
  return m;
}

ExecutionRecord run_in_memory_sequence(const CaseManifest& manifest,
                                       const SideConfig& cfg,
                                       RunSide side,
                                       const std::vector<OrderCommand>& cmds) {
  ExecutionRecord rec;
  rec.schema_version = std::string(kExecSchemaVersion);
  rec.case_id = manifest.case_id;
  rec.input_sha256 = manifest.input_sha256;
  rec.build_info = make_phase2_build_meta(cfg);
  rec.effective_config = cfg;
  rec.mcap_read_ok = true;
  rec.repeatability_status = RepeatabilityStatus::Passed;

  std::unique_ptr<IOrderBookAdapter> adapter;
  if (cfg.engine_id == "liquibook_v2") {
    adapter = std::make_unique<LiquibookAdapter>(cfg.fault_profile);
  } else {
    adapter = std::make_unique<ReferenceBookAdapter>(
        cfg.fault_profile, cfg.rule_version, cfg.pro_rata_rounding_policy);
  }

  uint64_t last_pos = 0;
  bool aborted_early = false;
  for (size_t i = 0; i < cmds.size(); ++i) {
    OrderCommand cmd = cmds[i];
    cmd.input_pos = static_cast<uint64_t>(i + 1);
    last_pos = cmd.input_pos;
    rec.actual_consumed_sequence.push_back(cmd);

    OrderBookStepResult step = adapter->ApplyCommand(cmd, side);
    for (auto& ev : step.events) {
      ev.run_side = side;
      ev.input_pos = cmd.input_pos;
      if (ev.raw_locator.empty()) {
        ev.raw_locator = "in_memory#pos=" + std::to_string(cmd.input_pos) +
                         ",ord=" + std::to_string(ev.output_ordinal);
      }
      rec.events.push_back(std::move(ev));
    }

    if (cfg.fault_profile == "abort-before-endmarker-at-pos-3" && cmd.input_pos == 3) {
      aborted_early = true;
      break;
    }

    CommandEndMarker marker;
    marker.input_pos = cmd.input_pos;
    marker.biz_seq = cmd.biz_seq;
    marker.end_status = step.end_status;
    marker.emitted_event_count = static_cast<uint32_t>(step.events.size());
    marker.source_read_status =
        step.diagnostic.empty() ? "ok" : step.diagnostic;
    rec.end_markers.push_back(std::move(marker));

    if (step.end_status == CommandEndStatus::Aborted) {
      aborted_early = true;
      break;
    }
  }

  if (!aborted_early) {
    const VisibilityScope scope =
        cfg.sample_full_queue ? VisibilityScope::FullQueueOrder : VisibilityScope::TotalsOnly;
    StateSample final_sample = adapter->CaptureStateSample(SamplePoint::EndOfRun, last_pos, scope);
    rec.order_reported_active_qty = final_sample.reported_active_qty_by_order;
    rec.order_raw_open_qty = final_sample.raw_open_qty_by_order;
    rec.state_samples.push_back(std::move(final_sample));
    rec.has_clean_eof_summary = true;
  } else {
    rec.has_clean_eof_summary = false;
  }
  return rec;
}

} // namespace

int handle_recovery_worker(const std::vector<std::string>& args) {
  std::optional<std::string> db_arg;
  std::optional<std::string> action_arg;
  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--db" && i + 1 < args.size()) {
      db_arg = args[++i];
    } else if (args[i] == "--action" && i + 1 < args.size()) {
      action_arg = args[++i];
    } else {
      std::cerr << "Unknown recovery-worker argument: " << args[i] << "\n";
      return 2;
    }
  }
  if (!db_arg.has_value() || !action_arg.has_value()) {
    std::cerr << "Usage: replaydelta recovery-worker --db <path> --action <seed100|sell37-crash-before|sell37-crash-after>\n";
    return 2;
  }

  RecoveryCoordinator coord;
  RecoverySummary summary;
  std::string err;
  if (!coord.OpenAndRecover(PathFromUtf8(*db_arg), summary, err)) {
    std::cerr << "recovery-worker OpenAndRecover failed: " << err << "\n";
    return 2;
  }

  if (*action_arg == "seed100") {
    for (uint64_t k = 1; k <= 100; ++k) {
      const auto res = coord.SubmitCommand("REQ_B" + std::to_string(k), make_equal_price_buy(k));
      if (res.status != SubmitStatus::Committed && res.status != SubmitStatus::ReusedExisting) {
        std::cerr << "seed100 failed at " << k << ": " << res.error_message << "\n";
        return 2;
      }
    }
    uint64_t cp_seq = 0;
    if (!coord.TakeCheckpoint(cp_seq, err) || cp_seq != 100) {
      std::cerr << "seed100 TakeCheckpoint failed: " << err << "\n";
      return 2;
    }
    return 0;
  }

  if (*action_arg == "sell37-crash-before") {
    SubmitHooks hooks;
    hooks.before_commit_hook = []() { std::_Exit(41); };
    (void)coord.SubmitCommand("S_37", make_sell_37(37), RunSide::Candidate, hooks);
    return 2; // Should never reach here.
  }

  if (*action_arg == "sell37-crash-after") {
    SubmitHooks hooks;
    hooks.after_commit_before_receipt_hook = []() { std::_Exit(42); };
    (void)coord.SubmitCommand("S_37", make_sell_37(37), RunSide::Candidate, hooks);
    return 2; // Should never reach here.
  }

  std::cerr << "Unknown recovery-worker action: " << *action_arg << "\n";
  return 2;
}

int handle_recovery_demo(const std::vector<std::string>& args) {
  std::optional<std::string> out_dir_arg;
  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--out-dir" && i + 1 < args.size()) {
      out_dir_arg = args[++i];
    } else if (args[i] == "--help" || args[i] == "-h") {
      std::cout << "Usage: replaydelta recovery-demo --out-dir <dir>\n";
      return 0;
    } else {
      std::cerr << "Unknown recovery-demo argument: " << args[i] << "\n";
      return 2;
    }
  }
  if (!out_dir_arg.has_value()) {
    std::cerr << "Missing --out-dir for recovery-demo\n";
    return 2;
  }

  const std::filesystem::path out_dir = PathFromUtf8(*out_dir_arg);
  std::string err;
  if (!ensure_dir(out_dir, err)) {
    std::cerr << err << "\n";
    return 2;
  }

  // Scenario A: Crash BEFORE commit (real subprocess _Exit(41)) -> recover -> retry S_37 -> fills B001..B037
  const std::filesystem::path db_before = out_dir / "hundred_before.db";
  std::error_code ec;
  std::filesystem::remove(db_before, ec);
  std::filesystem::remove(PathFromUtf8(PathToUtf8(db_before) + "-wal"), ec);
  std::filesystem::remove(PathFromUtf8(PathToUtf8(db_before) + "-shm"), ec);

  const ProcessRunResult seed_b = RunSelfSubprocess(
      {"recovery-worker", "--db", PathToUtf8(db_before), "--action", "seed100"});
  if (!seed_b.launched || seed_b.exit_code != 0) {
    std::cerr << "seed100 (before-case) failed\n";
    return 2;
  }
  const ProcessRunResult crash_b = RunSelfSubprocess(
      {"recovery-worker", "--db", PathToUtf8(db_before), "--action", "sell37-crash-before"});
  if (!crash_b.launched || crash_b.exit_code != 41) {
    std::cerr << "Expected subprocess exit 41 for crash-before, got " << crash_b.exit_code << "\n";
    return 2;
  }

  RecoveryCoordinator coord_before;
  RecoverySummary sum_before;
  if (!coord_before.OpenAndRecover(db_before, sum_before, err)) {
    std::cerr << "Recover (before-case) failed: " << err << "\n";
    return 2;
  }
  const SubmitOutcome retry_before = coord_before.SubmitCommand("S_37", make_sell_37(37), RunSide::Candidate);
  std::string ic_before;
  if (!coord_before.CheckStoreIntegrity(ic_before, err)) {
    std::cerr << "CheckStoreIntegrity (before-case) failed: " << err << "\n";
    return 2;
  }

  // Scenario B: Crash AFTER commit, BEFORE receipt (real subprocess _Exit(42)) -> recover ->
  // first retry S_37 (0 new trades, reused) -> advance state with B101 + S_post -> second retry S_37 (0 new trades)
  // -> payload conflict S_37(qty=38) -> compare vs uninterrupted baseline via VerdictEngine!
  const std::filesystem::path db_after = out_dir / "hundred_after.db";
  std::filesystem::remove(db_after, ec);
  std::filesystem::remove(PathFromUtf8(PathToUtf8(db_after) + "-wal"), ec);
  std::filesystem::remove(PathFromUtf8(PathToUtf8(db_after) + "-shm"), ec);

  const ProcessRunResult seed_a = RunSelfSubprocess(
      {"recovery-worker", "--db", PathToUtf8(db_after), "--action", "seed100"});
  if (!seed_a.launched || seed_a.exit_code != 0) {
    std::cerr << "seed100 (after-case) failed\n";
    return 2;
  }
  const ProcessRunResult crash_a = RunSelfSubprocess(
      {"recovery-worker", "--db", PathToUtf8(db_after), "--action", "sell37-crash-after"});
  if (!crash_a.launched || crash_a.exit_code != 42) {
    std::cerr << "Expected subprocess exit 42 for crash-after, got " << crash_a.exit_code << "\n";
    return 2;
  }

  RecoveryCoordinator coord_after;
  RecoverySummary sum_after;
  if (!coord_after.OpenAndRecover(db_after, sum_after, err)) {
    std::cerr << "Recover (after-case) failed: " << err << "\n";
    return 2;
  }
  const SubmitOutcome retry1_after = coord_after.SubmitCommand("S_37", make_sell_37(37), RunSide::Candidate);
  const StateSample sample_after_retry1 = coord_after.Adapter().CaptureStateSample(
      SamplePoint::AfterCommand, coord_after.LastCommittedSeq(), VisibilityScope::FullQueueOrder);

  // Advance book state after first retry, then retry S_37 a SECOND time across changed state.
  const SubmitOutcome post_b101 = coord_after.SubmitCommand("REQ_B101", make_post_buy_101(), RunSide::Candidate);
  const SubmitOutcome post_s3 = coord_after.SubmitCommand("REQ_S_POST", make_post_sell_3(), RunSide::Candidate);
  const SubmitOutcome retry2_after = coord_after.SubmitCommand("S_37", make_sell_37(37), RunSide::Candidate);
  const SubmitOutcome conflict_after = coord_after.SubmitCommand("S_37", make_sell_37(38), RunSide::Candidate);

  std::string ic_after;
  if (!coord_after.CheckStoreIntegrity(ic_after, err)) {
    std::cerr << "CheckStoreIntegrity (after-case) failed: " << err << "\n";
    return 2;
  }

  // Export committed journal to MCAP (read-only exchange artifact) and compare against uninterrupted run.
  const std::filesystem::path exported_mcap = out_dir / "recovered_committed.mcap";
  if (!coord_after.ExportCommittedToMcap(exported_mcap, "rd/orders", err)) {
    std::cerr << "ExportCommittedToMcap failed: " << err << "\n";
    return 2;
  }
  const auto mcap_sha = sha256_file_hex(exported_mcap, err);
  if (!mcap_sha.has_value()) {
    std::cerr << "sha256_file_hex failed: " << err << "\n";
    return 2;
  }

  SideConfig cfg;
  cfg.engine_id = "reference_book";
  cfg.rule_version = "price_time_fifo_v1";
  cfg.read_order = ReadOrder::BizSeqOrder;
  cfg.sample_full_queue = true;

  CaseManifest manifest;
  manifest.schema_version = std::string(kCaseSchemaVersion);
  manifest.case_id = "phase2a_hundred_equal_price_buys_recovery";
  manifest.description = "100 equal-price buys -> checkpoint -> sell 37 crash-after-commit -> recover + retry + advance + second retry vs uninterrupted run";
  manifest.initial_state_kind = InitialStateKind::EmptyBook;
  manifest.input_archive_path = "recovered_committed.mcap";
  manifest.input_sha256 = *mcap_sha;
  manifest.input_channel = "rd/orders";
  manifest.input_codec = InputCodec::RdOrderMcapV1;
  manifest.baseline_spec = cfg;
  manifest.candidate_spec = cfg;
  manifest.expected_invariants = {"fifo_priority", "conservation", "price_rule", "cancel_completeness"};

  std::vector<OrderCommand> full_seq;
  for (uint64_t k = 1; k <= 100; ++k) {
    full_seq.push_back(make_equal_price_buy(k));
  }
  full_seq.push_back(make_sell_37(37));
  full_seq.push_back(make_post_buy_101());
  full_seq.push_back(make_post_sell_3());

  const ExecutionRecord uninterrupted_rec =
      run_in_memory_sequence(manifest, cfg, RunSide::Baseline, full_seq);
  ExecutionRecord recovered_rec;
  if (!coord_after.ExportCommittedExecutionRecord(
          manifest.case_id,
          *mcap_sha,
          make_phase2_build_meta(cfg),
          cfg,
          RunSide::Candidate,
          recovered_rec,
          err)) {
    std::cerr << "ExportCommittedExecutionRecord failed: " << err << "\n";
    return 2;
  }

  OrderBookInvariantsEvaluator evaluator;
  VerdictEngine verdict_engine;
  const ReportModel cmp_report = verdict_engine.Evaluate(
      manifest, uninterrupted_rec, recovered_rec, evaluator);
  if (!ReportJsonSerializer::WriteToFile(cmp_report, out_dir / "report.json", err) ||
      !ReportMarkdownRenderer::WriteToFile(cmp_report, out_dir / "report.md", err)) {
    std::cerr << "Failed writing recovery-demo compare report: " << err << "\n";
    return 2;
  }

  // Measure dual-path performance separately (in-memory only vs WAL FULL durable commit).
  std::vector<double> mem_us;
  mem_us.reserve(full_seq.size());
  ReferenceBookAdapter bench_mem;
  const auto mem_t0 = std::chrono::steady_clock::now();
  for (const auto& c : full_seq) {
    const auto s0 = std::chrono::steady_clock::now();
    (void)bench_mem.ApplyCommand(c, RunSide::Baseline);
    const auto s1 = std::chrono::steady_clock::now();
    mem_us.push_back(std::chrono::duration<double, std::micro>(s1 - s0).count());
  }
  const double mem_total_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - mem_t0).count();
  const LatencyStats mem_stats = compute_latency_stats(std::move(mem_us), mem_total_ms);

  const std::filesystem::path db_bench = out_dir / "bench_wal.db";
  std::filesystem::remove(db_bench, ec);
  std::filesystem::remove(PathFromUtf8(PathToUtf8(db_bench) + "-wal"), ec);
  std::filesystem::remove(PathFromUtf8(PathToUtf8(db_bench) + "-shm"), ec);
  RecoveryCoordinator bench_coord;
  RecoverySummary bench_sum;
  if (!bench_coord.OpenAndRecover(db_bench, bench_sum, err)) {
    std::cerr << "Recovery benchmark OpenAndRecover failed: " << err << "\n";
    return 2;
  }
  std::vector<double> wal_us;
  wal_us.reserve(full_seq.size());
  const auto wal_t0 = std::chrono::steady_clock::now();
  for (size_t i = 0; i < full_seq.size(); ++i) {
    const auto s0 = std::chrono::steady_clock::now();
    const SubmitOutcome b_out =
        bench_coord.SubmitCommand("BENCH_" + std::to_string(i + 1), full_seq[i], RunSide::Baseline);
    const auto s1 = std::chrono::steady_clock::now();
    if (b_out.status != SubmitStatus::Committed) {
      std::cerr << "Recovery benchmark SubmitCommand failed: " << b_out.error_message << "\n";
      return 2;
    }
    wal_us.push_back(std::chrono::duration<double, std::micro>(s1 - s0).count());
  }
  const double wal_total_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wal_t0).count();
  const LatencyStats wal_stats = compute_latency_stats(std::move(wal_us), wal_total_ms);

  // Verify exact acceptance criteria.
  bool buyer_order_1_37_ok = (retry1_after.step_result.events.size() == 37);
  for (size_t i = 0; buyer_order_1_37_ok && i < 37; ++i) {
    std::ostringstream exp_id;
    exp_id << "B" << std::setw(3) << std::setfill('0') << (i + 1);
    if (retry1_after.step_result.events[i].counterparty_order_id != exp_id.str() ||
        retry1_after.step_result.events[i].qty_lots != 1) {
      buyer_order_1_37_ok = false;
    }
  }

  bool resting_38_100_ok = (sample_after_retry1.bid_queue_levels.size() == 1 &&
                            sample_after_retry1.bid_queue_levels[0].orders.size() == 63);
  for (size_t i = 0; resting_38_100_ok && i < 63; ++i) {
    std::ostringstream exp_id;
    exp_id << "B" << std::setw(3) << std::setfill('0') << (i + 38);
    const auto& entry = sample_after_retry1.bid_queue_levels[0].orders[i];
    if (entry.order_id != exp_id.str() || entry.active_qty != 1) {
      resting_38_100_ok = false;
    }
  }

  const bool all_ok =
      (crash_b.exit_code == 41) &&
      (sum_before.last_committed_seq == 100) &&
      (retry_before.status == SubmitStatus::Committed && retry_before.seq == 101 &&
       retry_before.step_result.events.size() == 37) &&
      (crash_a.exit_code == 42) &&
      (sum_after.restored_checkpoint_seq == 100 && sum_after.replayed_suffix_events == 1 &&
       sum_after.last_committed_seq == 101) &&
      (retry1_after.status == SubmitStatus::ReusedExisting && retry1_after.reused &&
       retry1_after.seq == 101) &&
      (post_b101.status == SubmitStatus::Committed && post_s3.status == SubmitStatus::Committed) &&
      (retry2_after.status == SubmitStatus::ReusedExisting && retry2_after.reused &&
       retry2_after.seq == 101 && retry2_after.step_result == retry1_after.step_result) &&
      (conflict_after.status == SubmitStatus::PayloadConflict) &&
      buyer_order_1_37_ok &&
      resting_38_100_ok &&
      (ic_before == "ok" && ic_after == "ok") &&
      (cmp_report.attribution_status == AttributionStatus::ComparableMatch && cmp_report.exit_code == 0);

  nlohmann::json summary_json{
      {"schema_version", "rd.phase2a.recovery_demo.v1"},
      {"sqlite_lib_version", JournalStore::SqliteLibVersion()},
      {"all_acceptance_checks_passed", all_ok},
      {"crash_before_commit",
       {{"subprocess_exit_code", crash_b.exit_code},
        {"recovered_last_seq", sum_before.last_committed_seq},
        {"retry_status", std::string(to_string(retry_before.status))},
        {"retry_trades", retry_before.step_result.events.size()},
        {"integrity_check", ic_before}}},
      {"crash_after_commit_before_receipt",
       {{"subprocess_exit_code", crash_a.exit_code},
        {"restored_checkpoint_seq", sum_after.restored_checkpoint_seq},
        {"replayed_suffix_events", sum_after.replayed_suffix_events},
        {"retry1_status", std::string(to_string(retry1_after.status))},
        {"retry1_reused", retry1_after.reused},
        {"buyers_1_to_37_exact_order", buyer_order_1_37_ok},
        {"resting_38_to_100_exact_order", resting_38_100_ok},
        {"retry2_after_state_advance_status", std::string(to_string(retry2_after.status))},
        {"retry2_zero_new_trades", retry2_after.reused && retry2_after.seq == 101},
        {"payload_conflict_status", std::string(to_string(conflict_after.status))},
        {"integrity_check", ic_after}}},
      {"uninterrupted_comparison",
       {{"attribution_status", std::string(to_string(cmp_report.attribution_status))},
        {"exit_code", cmp_report.exit_code},
        {"baseline_violations", cmp_report.baseline_violations.size()},
        {"candidate_violations", cmp_report.candidate_violations.size()}}},
      {"dual_path_performance_separate",
       {{"in_memory_only",
         {{"commands", mem_stats.count},
          {"total_ms", mem_stats.total_ms},
          {"ops_per_sec", mem_stats.ops_per_sec},
          {"p50_us", mem_stats.p50_us},
          {"p99_us", mem_stats.p99_us}}},
        {"recoverable_wal_full",
         {{"commands", wal_stats.count},
          {"total_ms", wal_stats.total_ms},
          {"ops_per_sec", wal_stats.ops_per_sec},
          {"p50_us", wal_stats.p50_us},
          {"p99_us", wal_stats.p99_us}}}}}};

  if (!write_text_file(out_dir / "recovery_demo_report.json", summary_json.dump(2) + "\n", err)) {
    std::cerr << err << "\n";
    return 2;
  }

  std::ostringstream md;
  md << "# ReplayDelta Phase 2A 恢复验收报告（100 笔同价买单）\n\n";
  md << "- SQLite 静态链接版本: `" << JournalStore::SqliteLibVersion() << "` (`WAL` + `synchronous=FULL`)\n";
  md << "- 全部硬性验收项通过: **`" << (all_ok ? "PASS" : "FAIL") << "`**\n";
  md << "- 提交前崩溃子进程退出码: `" << crash_b.exit_code << "` -> 恢复 `seq=" << sum_before.last_committed_seq
     << "` -> 重试 `S_37` 成交 `" << retry_before.step_result.events.size() << "` 笔 (`" << ic_before << "`)\n";
  md << "- 提交后回执前崩溃子进程退出码: `" << crash_a.exit_code << "` -> 恢复快照 `seq="
     << sum_after.restored_checkpoint_seq << "` + 重放后缀 `" << sum_after.replayed_suffix_events
     << "` 条 -> 首次重试 `" << to_string(retry1_after.status) << "` -> 推进盘口后二次重试 `"
     << to_string(retry2_after.status) << "`（零新增成交）-> 异载荷 `" << to_string(conflict_after.status)
     << "` (`" << ic_after << "`)\n";
  md << "- 买方 `B001..B037` 严格按序成交: `" << (buyer_order_1_37_ok ? "true" : "false")
     << "`；余量 `B038..B100` 严格保留: `" << (resting_38_100_ok ? "true" : "false") << "`\n";
  md << "- 与不中断连续运行 `VerdictEngine` 对照: `" << to_string(cmp_report.attribution_status)
     << "` (exit_code=`" << cmp_report.exit_code << "`)\n\n";
  md << "## 双路径性能分开度量（严禁混同比较）\n\n";
  md << "| 路径 | 命令数 | 总耗时 (ms) | 吞吐 (ops/s) | P50 (us) | P99 (us) |\n";
  md << "| --- | ---: | ---: | ---: | ---: | ---: |\n";
  md << std::fixed << std::setprecision(2);
  md << "| 纯内存撮合 (`in_memory_only`) | " << mem_stats.count << " | " << mem_stats.total_ms
     << " | " << mem_stats.ops_per_sec << " | " << mem_stats.p50_us << " | " << mem_stats.p99_us << " |\n";
  md << "| 可恢复 WAL `FULL` (`recoverable_wal_full`) | " << wal_stats.count << " | " << wal_stats.total_ms
     << " | " << wal_stats.ops_per_sec << " | " << wal_stats.p50_us << " | " << wal_stats.p99_us << " |\n";
  if (!write_text_file(out_dir / "recovery_demo_report.md", md.str(), err)) {
    std::cerr << err << "\n";
    return 2;
  }

  std::cout << "[ReplayDelta Phase 2A recovery-demo] sqlite=" << JournalStore::SqliteLibVersion()
            << " passed=" << (all_ok ? "true" : "false")
            << " compare_exit=" << cmp_report.exit_code << "\n";
  return all_ok ? 0 : 14;
}

int handle_chunk_diff(const std::vector<std::string>& args) {
  std::optional<std::string> baseline_arg;
  std::optional<std::string> candidate_arg;
  std::optional<std::string> out_dir_arg;
  size_t chunk_size = ChunkDigester::kDefaultChunkSize;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--baseline" && i + 1 < args.size()) {
      baseline_arg = args[++i];
    } else if (args[i] == "--candidate" && i + 1 < args.size()) {
      candidate_arg = args[++i];
    } else if (args[i] == "--out-dir" && i + 1 < args.size()) {
      out_dir_arg = args[++i];
    } else if (args[i] == "--chunk-size" && i + 1 < args.size()) {
      uint64_t cs = 0;
      if (!parse_u64(args[++i], cs) || cs == 0) {
        std::cerr << "Invalid --chunk-size\n";
        return 2;
      }
      chunk_size = static_cast<size_t>(cs);
    } else if (args[i] == "--help" || args[i] == "-h") {
      std::cout << "Usage: replaydelta chunk-diff --baseline <a.jsonl> --candidate <b.jsonl> [--chunk-size N] --out-dir <dir>\n";
      return 0;
    } else {
      std::cerr << "Unknown chunk-diff argument: " << args[i] << "\n";
      return 2;
    }
  }

  if (!baseline_arg.has_value() || !candidate_arg.has_value() || !out_dir_arg.has_value()) {
    std::cerr << "Missing required arguments for chunk-diff\n";
    return 2;
  }

  ExecutionRecord b_rec, c_rec;
  std::string err;
  if (!ExecutionStreamReader::Read(PathFromUtf8(*baseline_arg), b_rec, err) ||
      !ExecutionStreamReader::Read(PathFromUtf8(*candidate_arg), c_rec, err)) {
    std::cerr << "Failed reading execution stream: " << err << "\n";
    return 2;
  }

  const std::filesystem::path out_dir = PathFromUtf8(*out_dir_arg);
  if (!ensure_dir(out_dir, err)) {
    std::cerr << err << "\n";
    return 2;
  }

  const bool incomplete_stream =
      (!b_rec.mcap_read_ok || !c_rec.mcap_read_ok ||
       b_rec.has_truncated_tail || c_rec.has_truncated_tail);
  const ChunkDiffLocation loc = BlockDiffLocator::LocateFirstDivergentChunk(b_rec, c_rec, chunk_size);

  nlohmann::json j{
      {"schema_version", "rd.chunk_diff.v1"},
      {"chunk_size", chunk_size},
      {"incomplete_evidence", incomplete_stream},
      {"baseline_mcap_read_ok", b_rec.mcap_read_ok},
      {"candidate_mcap_read_ok", c_rec.mcap_read_ok},
      {"baseline_has_truncated_tail", b_rec.has_truncated_tail},
      {"candidate_has_truncated_tail", c_rec.has_truncated_tail},
      {"diverged", loc.diverged},
      {"total_baseline_chunks", loc.total_baseline_chunks},
      {"total_candidate_chunks", loc.total_candidate_chunks},
      {"chunks_skipped", loc.chunks_skipped},
      {"first_divergent_chunk_index",
       loc.first_divergent_chunk_index.has_value() ? nlohmann::json(*loc.first_divergent_chunk_index)
                                                   : nlohmann::json(nullptr)},
      {"chunk_start_pos", loc.chunk_start_pos},
      {"chunk_end_pos", loc.chunk_end_pos},
      {"baseline_chunk_sha256", loc.baseline_chunk_sha256},
      {"candidate_chunk_sha256", loc.candidate_chunk_sha256},
      {"first_diff_input_pos",
       loc.first_diff_input_pos.has_value() ? nlohmann::json(*loc.first_diff_input_pos)
                                            : nlohmann::json(nullptr)},
      {"first_diff_output_ordinal",
       loc.first_diff_output_ordinal.has_value() ? nlohmann::json(*loc.first_diff_output_ordinal)
                                                 : nlohmann::json(nullptr)},
      {"diff_kind", incomplete_stream && !loc.diverged ? std::string("IncompleteEvidence") : loc.diff_kind},
      {"field_name", loc.field_name},
      {"baseline_value", loc.baseline_value},
      {"candidate_value", loc.candidate_value},
      {"baseline_locator", loc.baseline_locator},
      {"candidate_locator", loc.candidate_locator}};
  if (!write_text_file(out_dir / "chunk_diff_report.json", j.dump(2) + "\n", err)) {
    std::cerr << err << "\n";
    return 2;
  }

  std::ostringstream md;
  md << "# ReplayDelta 分块摘要定位报告\n\n";
  md << "- 块大小 (`chunk_size`): `" << chunk_size << "`（按完整命令边界切块，非字节截断、非点状态二分）\n";
  md << "- 块总数: Baseline `" << loc.total_baseline_chunks << "` / Candidate `" << loc.total_candidate_chunks << "`\n";
  md << "- 跳过一致前缀块数: `" << loc.chunks_skipped << "`\n";
  md << "- 证据不完整 (`incomplete_evidence`): `" << (incomplete_stream ? "true" : "false") << "`\n";
  md << "- 是否检出差异: `" << (loc.diverged ? "true" : "false") << "`\n";
  if (loc.diverged) {
    md << "- 首个不一致块: `#" << loc.first_divergent_chunk_index.value_or(0)
       << "` (`[" << loc.chunk_start_pos << " .. " << loc.chunk_end_pos << "]`)\n";
    md << "- 块内首差异点: `input_pos=" << loc.first_diff_input_pos.value_or(0)
       << "` (`" << loc.diff_kind << "` / `" << loc.field_name << "`: `"
       << loc.baseline_value << "` vs `" << loc.candidate_value << "`)\n";
  }
  if (!write_text_file(out_dir / "chunk_diff_report.md", md.str(), err)) {
    std::cerr << err << "\n";
    return 2;
  }

  std::cout << "[ReplayDelta chunk-diff] diverged=" << (loc.diverged ? "true" : "false")
            << " incomplete=" << (incomplete_stream ? "true" : "false")
            << " skipped=" << loc.chunks_skipped << "\n";
  if (incomplete_stream) {
    return 12;
  }
  return loc.diverged ? 10 : 0;
}

int handle_reduce(const std::vector<std::string>& args) {
  std::optional<std::string> case_arg;
  std::optional<std::string> out_dir_arg;
  bool preserve_convergence = false;
  ReductionBudget budget;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--case" && i + 1 < args.size()) {
      case_arg = args[++i];
    } else if (args[i] == "--out-dir" && i + 1 < args.size()) {
      out_dir_arg = args[++i];
    } else if (args[i] == "--preserve-convergence") {
      preserve_convergence = true;
    } else if (args[i] == "--max-reruns" && i + 1 < args.size()) {
      uint64_t v = 0;
      if (!parse_u64(args[++i], v) || v == 0) {
        std::cerr << "Invalid --max-reruns\n";
        return 2;
      }
      budget.max_reruns = static_cast<size_t>(v);
    } else if (args[i] == "--time-budget-ms" && i + 1 < args.size()) {
      uint64_t v = 0;
      if (!parse_u64(args[++i], v) || v == 0 ||
          v > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
        std::cerr << "Invalid --time-budget-ms\n";
        return 2;
      }
      budget.time_budget_ms = static_cast<int64_t>(v);
    } else if (args[i] == "--help" || args[i] == "-h") {
      std::cout << "Usage: replaydelta reduce --case <case.json> [--preserve-convergence] [--max-reruns N] [--time-budget-ms MS] --out-dir <dir>\n";
      return 0;
    } else {
      std::cerr << "Unknown reduce argument: " << args[i] << "\n";
      return 2;
    }
  }
  if (!case_arg.has_value() || !out_dir_arg.has_value()) {
    std::cerr << "Missing --case or --out-dir for reduce\n";
    return 2;
  }

  CaseManifest manifest;
  std::string err;
  if (!load_case_manifest(PathFromUtf8(*case_arg), manifest, err)) {
    std::cerr << "Failed to load CaseManifest: " << err << "\n";
    return 2;
  }

  // Enforce frozen input archive SHA-256 verification before reading commands.
  const auto actual_archive_sha = sha256_file_hex(manifest.resolved_input_path, err);
  if (!actual_archive_sha.has_value()) {
    std::cerr << "Failed hashing input archive for reduce: " << err << "\n";
    return 2;
  }
  if (*actual_archive_sha != manifest.input_sha256) {
    std::cerr << "InputSha256Mismatch in reduce: manifest expects '" << manifest.input_sha256
              << "', archive file has '" << *actual_archive_sha << "'\n";
    return 2;
  }

  replaydelta::io::mcap::McapArchiveReader reader;
  const ArchiveReadResult read_res = reader.ReadCommands(manifest, manifest.baseline_spec.read_order);
  if (!read_res.mcap_read_ok || read_res.error_kind != ArchiveErrorKind::None) {
    std::cerr << "Failed to read commands for reduction: " << read_res.mcap_read_error << "\n";
    return 2;
  }

  std::unordered_map<uint64_t, size_t> cand_order_rank;
  const bool diff_read_order = (manifest.baseline_spec.read_order != manifest.candidate_spec.read_order);
  std::vector<OrderCommand> cand_orig_cmds = read_res.commands;
  if (diff_read_order) {
    const ArchiveReadResult cand_read = reader.ReadCommands(manifest, manifest.candidate_spec.read_order);
    if (!cand_read.mcap_read_ok || cand_read.error_kind != ArchiveErrorKind::None) {
      std::cerr << "Failed to read candidate commands for reduction: " << cand_read.mcap_read_error << "\n";
      return 2;
    }
    cand_orig_cmds = cand_read.commands;
    for (size_t idx = 0; idx < cand_orig_cmds.size(); ++idx) {
      cand_order_rank[cand_orig_cmds[idx].biz_seq] = idx;
    }
  }

  auto order_for_candidate = [&](const std::vector<OrderCommand>& sub) -> std::vector<OrderCommand> {
    if (!diff_read_order) {
      return sub;
    }
    std::vector<OrderCommand> ordered = sub;
    std::stable_sort(ordered.begin(), ordered.end(),
                     [&](const OrderCommand& a, const OrderCommand& b) {
                       const auto ia = cand_order_rank.find(a.biz_seq);
                       const auto ib = cand_order_rank.find(b.biz_seq);
                       const size_t ra = (ia != cand_order_rank.end()) ? ia->second : SIZE_MAX;
                       const size_t rb = (ib != cand_order_rank.end()) ? ib->second : SIZE_MAX;
                       return ra < rb;
                     });
    return ordered;
  };

  OrderBookInvariantsEvaluator evaluator;
  VerdictEngine verdict_engine;
  const ExecutionRecord orig_base =
      run_in_memory_sequence(manifest, manifest.baseline_spec, RunSide::Baseline, read_res.commands);
  const ExecutionRecord orig_cand =
      run_in_memory_sequence(manifest, manifest.candidate_spec, RunSide::Candidate, cand_orig_cmds);
  const ReportModel orig_report = verdict_engine.Evaluate(manifest, orig_base, orig_cand, evaluator);

  const auto sig = FailureSignature::ExtractFromReport(orig_report, preserve_convergence);
  if (!sig.has_value()) {
    std::cerr << "Original case produced no reducible failure signature (attribution="
              << to_string(orig_report.attribution_status) << ")\n";
    return 2;
  }

  ReductionEvalFn eval_fn = [&](const std::vector<OrderCommand>& sub) -> std::optional<ReportModel> {
    const ExecutionRecord b = run_in_memory_sequence(manifest, manifest.baseline_spec, RunSide::Baseline, sub);
    const ExecutionRecord c =
        run_in_memory_sequence(manifest, manifest.candidate_spec, RunSide::Candidate, order_for_candidate(sub));
    return verdict_engine.Evaluate(manifest, b, c, evaluator);
  };

  const ReductionComparisonReport cmp =
      CompareReducers(read_res.commands, orig_base, *sig, eval_fn, budget);

  const std::filesystem::path out_dir = PathFromUtf8(*out_dir_arg);
  if (!ensure_dir(out_dir, err)) {
    std::cerr << err << "\n";
    return 2;
  }

  auto serialize_outcome = [](const ReductionOutcome& o) {
    nlohmann::json ids = nlohmann::json::array();
    for (const auto& c : o.reduced_commands) {
      ids.push_back(c.order_id + "#" + std::to_string(c.biz_seq));
    }
    return nlohmann::json{
        {"algorithm_name", o.algorithm_name},
        {"succeeded", o.succeeded},
        {"preserved_signature", o.preserved_signature},
        {"original_command_count", o.original_command_count},
        {"final_command_count", o.final_command_count},
        {"reruns", o.reruns},
        {"drift_rejections", o.drift_rejections},
        {"skipped_invalid_trials", o.skipped_invalid_trials},
        {"elapsed_ms", o.elapsed_ms},
        {"reduced_order_sequence", std::move(ids)}};
  };

  nlohmann::json j{
      {"schema_version", "rd.reduction_report.v1"},
      {"case_id", manifest.case_id},
      {"target_signature",
       {{"attribution_status", std::string(to_string(sig->attribution_status))},
        {"anchor_order_id", sig->anchor_order_id},
        {"anchor_biz_seq", sig->anchor_biz_seq},
        {"diff_field_name", sig->diff_field_name},
        {"require_final_convergence", sig->require_final_convergence}}},
      {"budget", {{"max_reruns", budget.max_reruns}, {"time_budget_ms", budget.time_budget_ms}}},
      {"dag_preserving_reducer", serialize_outcome(cmp.dag_outcome)},
      {"ddmin_baseline", serialize_outcome(cmp.ddmin_outcome)}};
  if (!write_text_file(out_dir / "reduction_report.json", j.dump(2) + "\n", err)) {
    std::cerr << err << "\n";
    return 2;
  }

  std::ostringstream md;
  md << "# ReplayDelta 案例缩减对照报告 (`" << manifest.case_id << "`)\n\n";
  md << "- 目标稳定签名锚点: `order_id=" << sig->anchor_order_id
     << "`, `biz_seq=" << sig->anchor_biz_seq << "`, `field=" << sig->diff_field_name
     << "`, `preserve_convergence=" << (sig->require_final_convergence ? "true" : "false") << "`\n";
  md << "- 共享预算: `max_reruns=" << budget.max_reruns << "`, `time_budget_ms=" << budget.time_budget_ms << "`\n\n";
  md << "| 算法 | 保持原签名 | 原始步骤 | 缩减后步骤 | 重跑次数 | 漂移拦截 | 耗时 (ms) |\n";
  md << "| --- | --- | ---: | ---: | ---: | ---: | ---: |\n";
  md << std::fixed << std::setprecision(2);
  md << "| DAG 依赖保持缩减 | " << (cmp.dag_outcome.preserved_signature ? "100%" : "FAIL")
     << " | " << cmp.dag_outcome.original_command_count << " | " << cmp.dag_outcome.final_command_count
     << " | " << cmp.dag_outcome.reruns << " | " << cmp.dag_outcome.drift_rejections
     << " | " << cmp.dag_outcome.elapsed_ms << " |\n";
  md << "| 公平谓词 `ddmin` | " << (cmp.ddmin_outcome.preserved_signature ? "100%" : "FAIL")
     << " | " << cmp.ddmin_outcome.original_command_count << " | " << cmp.ddmin_outcome.final_command_count
     << " | " << cmp.ddmin_outcome.reruns << " | " << cmp.ddmin_outcome.drift_rejections
     << " | " << cmp.ddmin_outcome.elapsed_ms << " |\n";
  if (!write_text_file(out_dir / "reduction_report.md", md.str(), err)) {
    std::cerr << err << "\n";
    return 2;
  }

  std::cout << "[ReplayDelta reduce] dag=" << cmp.dag_outcome.final_command_count
            << " (" << cmp.dag_outcome.reruns << " reruns) vs ddmin="
            << cmp.ddmin_outcome.final_command_count << " (" << cmp.ddmin_outcome.reruns
            << " reruns)\n";
  return (cmp.dag_outcome.preserved_signature && cmp.ddmin_outcome.preserved_signature) ? 0 : 14;
}

} // namespace replaydelta::cli
