#include <catch_amalgamated.hpp>

#include "replaydelta/adapters/orderbook/json_codecs.hpp"
#include "replaydelta/adapters/orderbook/mcap_archive_reader.hpp"
#include "replaydelta/adapters/orderbook/mcap_fixture_writer.hpp"
#include "replaydelta/adapters/orderbook/orderbook_invariants.hpp"
#include "replaydelta/adapters/orderbook/orderbook_runner.hpp"
#include "replaydelta/adapters/orderbook/reference_adapter.hpp"
#include "replaydelta/adapters/orderbook/verdict_engine.hpp"
#include "replaydelta/core/util/utf8_path.hpp"
#if REPLAYDELTA_HAS_RECOVERY
#include "replaydelta/recovery/journal_store.hpp"
#include "replaydelta/recovery/recovery_coordinator.hpp"
#include "replaydelta/recovery/recovery_suite.hpp"
#endif

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>

using namespace replaydelta::adapters::orderbook;
using namespace replaydelta::core;
#if REPLAYDELTA_HAS_RECOVERY
using namespace replaydelta::recovery;
#endif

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

#if REPLAYDELTA_HAS_RECOVERY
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
#endif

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

  // Rule exploration boundary note + recommendation (also preserved by BridgeOrderBookReport!)
  const ReportModel explored = engine.Evaluate(manifest, baseline, candidate, evaluator);
  CHECK(is_clean_ascii(explored.recommended_next_experiment));
  CHECK(is_clean_ascii(explored.exploration_boundary_note));
  CHECK(explored.exploration_boundary_note.find("External-feedback isolation") != std::string::npos);
  const DiffReport bridged_explored = BridgeOrderBookReport(explored, "orderbook");
  REQUIRE(bridged_explored.metadata.contains("orderbook"));
  CHECK(bridged_explored.metadata["orderbook"].value("exploration_boundary_note", "").find(
            "External-feedback isolation") != std::string::npos);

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

TEST_CASE("Stage 2A P1: McapArchiveReader preserves order_id type errors and detects LogTimeOrder index drops", "[orderbook_recovery]") {
  const auto tmp = make_temp_dir("mcap_p1");
  std::string err;

  // 1. Non-string order_id (integer 123) must preserve extract_strict_string error message (not "must not be empty").
  {
    const auto bad_type_mcap = tmp / "bad_order_id_type.mcap";
    McapFixtureOptions opts;
    const std::vector<McapFixtureMessage> msgs{
        {1, 1000, 1000,
         R"({"biz_seq":1,"cmd_type":"NewLimit","order_id":123,"side":"Buy","price_ticks":100,"qty_lots":10})"}};
    REQUIRE(McapFixtureWriter::WriteRawMessages(bad_type_mcap, opts, msgs, err));

    CaseManifest manifest;
    manifest.resolved_input_path = bad_type_mcap;
    manifest.input_channel = "rd/orders";
    manifest.input_codec = InputCodec::RdOrderMcapV1;

    McapArchiveReader reader;
    const ArchiveReadResult res = reader.ReadCommands(manifest, ReadOrder::FileOrder);
    CHECK_FALSE(res.mcap_read_ok);
    CHECK(res.error_kind == ArchiveErrorKind::ValidationError);
    CHECK(res.mcap_read_error.find("Missing or non-string field 'order_id'") != std::string::npos);
    CHECK(res.mcap_read_error.find("must not be empty") == std::string::npos);
  }

  // 2. Empty string order_id "" explicitly reports "order_id must not be empty".
  {
    const auto empty_id_mcap = tmp / "empty_order_id.mcap";
    McapFixtureOptions opts;
    const std::vector<McapFixtureMessage> msgs{
        {1, 1000, 1000,
         R"({"biz_seq":1,"cmd_type":"NewLimit","order_id":"","side":"Buy","price_ticks":100,"qty_lots":10})"}};
    REQUIRE(McapFixtureWriter::WriteRawMessages(empty_id_mcap, opts, msgs, err));

    CaseManifest manifest;
    manifest.resolved_input_path = empty_id_mcap;
    manifest.input_channel = "rd/orders";
    manifest.input_codec = InputCodec::RdOrderMcapV1;

    McapArchiveReader reader;
    const ArchiveReadResult res = reader.ReadCommands(manifest, ReadOrder::FileOrder);
    CHECK_FALSE(res.mcap_read_ok);
    CHECK(res.error_kind == ArchiveErrorKind::ValidationError);
    CHECK(res.mcap_read_error.find("order_id must not be empty") != std::string::npos);
  }

  // 3. Corrupt MCAP MessageIndex omitting 1 of 2 messages in LogTimeOrder pass -> ContainerOrIndexError!
  {
    const auto drop_mcap = tmp / "logtime_index_drop.mcap";
    McapFixtureOptions opts;
    const std::vector<RdOrderFixtureRecord> recs{
        {1, 1000, 1, CommandType::NewLimit, "A", OrderSide::Buy, 100, 10},
        {2, 2000, 2, CommandType::NewLimit, "B", OrderSide::Buy, 100, 10}};
    REQUIRE(McapFixtureWriter::WriteRdOrderMessages(drop_mcap, opts, recs, err));

    // Read raw MCAP bytes and patch the MessageIndex record (opcode 0x07) records_byte_len from 32 -> 16
    // so FileOrder still sees 2 messages while LogTimeOrder sees only 1 message.
    std::vector<uint8_t> bytes;
    {
      std::ifstream ifs(drop_mcap, std::ios::binary);
      REQUIRE(ifs.good());
      bytes.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    }
    REQUIRE(bytes.size() > 16);

    auto read_u64 = [&](size_t off) -> uint64_t {
      uint64_t v = 0;
      for (size_t k = 0; k < 8; ++k) v |= (static_cast<uint64_t>(bytes[off + k]) << (8 * k));
      return v;
    };
    auto read_u32 = [&](size_t off) -> uint32_t {
      uint32_t v = 0;
      for (size_t k = 0; k < 4; ++k) v |= (static_cast<uint32_t>(bytes[off + k]) << (8 * k));
      return v;
    };
    auto write_u32 = [&](size_t off, uint32_t v) {
      for (size_t k = 0; k < 4; ++k) bytes[off + k] = static_cast<uint8_t>((v >> (8 * k)) & 0xFFu);
    };

    // Walk MCAP records after 8-byte magic header to find opcode 0x07 (MessageIndex) with records_len == 32.
    bool patched = false;
    size_t pos = 8;
    while (pos + 9 <= bytes.size() - 8) {
      const uint8_t opcode = bytes[pos];
      const uint64_t rec_len = read_u64(pos + 1);
      const size_t body = pos + 9;
      if (body + rec_len > bytes.size()) break;
      if (opcode == 0x07 && rec_len >= 6) {
        const uint32_t records_byte_len = read_u32(body + 2);
        if (records_byte_len == 32) {
          write_u32(body + 2, 16);
          patched = true;
          break;
        }
      }
      pos = body + static_cast<size_t>(rec_len);
    }
    REQUIRE(patched);

    {
      std::ofstream ofs(drop_mcap, std::ios::binary | std::ios::trunc);
      REQUIRE(ofs.good());
      ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    CaseManifest manifest;
    manifest.resolved_input_path = drop_mcap;
    manifest.input_channel = "rd/orders";
    manifest.input_codec = InputCodec::RdOrderMcapV1;

    McapArchiveReader reader;
    const ArchiveReadResult file_res = reader.ReadCommands(manifest, ReadOrder::FileOrder);
    REQUIRE(file_res.mcap_read_ok);
    REQUIRE(file_res.commands.size() == 2);

    const ArchiveReadResult lt_res = reader.ReadCommands(manifest, ReadOrder::LogTimeOrder);
    CHECK_FALSE(lt_res.mcap_read_ok);
    CHECK(lt_res.error_kind == ArchiveErrorKind::ContainerOrIndexError);
    CHECK(lt_res.mcap_read_error.find("MCAP index inconsistency") != std::string::npos);
  }

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}

TEST_CASE("Stage 2B coverage: RestoreFullSnapshot validation, OrderBook invariants, and BridgeOrderBookReport missing_baseline", "[orderbook_recovery]") {
  // 1. ReferenceBookAdapter::RestoreFullSnapshot rejects tampered cancelled/conservation invariants
  {
    ReferenceBookAdapter adapter;
    OrderCommand buy;
    buy.input_pos = 1;
    buy.biz_seq = 1;
    buy.cmd_type = CommandType::NewLimit;
    buy.order_id = "O1";
    buy.side = OrderSide::Buy;
    buy.price_ticks = 100;
    buy.qty_lots = 10;
    adapter.ApplyCommand(buy, RunSide::Baseline);

    const std::string valid_snap = adapter.CaptureFullSnapshot(1);
    const nlohmann::json base_doc = nlohmann::json::parse(valid_snap);
    uint64_t restored_seq = 0;
    std::string err;

    // 1a. cancelled=true with cancelled_qty=0 must fail
    {
      nlohmann::json bad = base_doc;
      bad["orders"][0]["cancelled"] = true;
      bad["orders"][0]["cancelled_qty"] = 0;
      ReferenceBookAdapter target;
      CHECK_FALSE(target.RestoreFullSnapshot(bad.dump(), restored_seq, err));
      CHECK(err.find("cancelled") != std::string::npos);
    }

    // 1b. cancelled=false with cancelled_qty>0 must fail
    {
      nlohmann::json bad = base_doc;
      bad["orders"][0]["cancelled"] = false;
      bad["orders"][0]["cancelled_qty"] = 2;
      ReferenceBookAdapter target;
      CHECK_FALSE(target.RestoreFullSnapshot(bad.dump(), restored_seq, err));
      CHECK(err.find("cancelled") != std::string::npos);
    }

    // 1c. Conservation mismatch (cancelled=true => active=0, filled(3) + active(0) + cancelled(4) != initial(10)) must fail
    {
      nlohmann::json bad = base_doc;
      bad["orders"][0]["cancelled"] = true;
      bad["orders"][0]["filled_qty"] = 3;
      bad["orders"][0]["cancelled_qty"] = 4;
      bad["bids"] = nlohmann::json::array();
      ReferenceBookAdapter target;
      CHECK_FALSE(target.RestoreFullSnapshot(bad.dump(), restored_seq, err));
      CHECK(err.find("conservation") != std::string::npos);
    }
  }

  // 2. OrderBookInvariantsEvaluator detects PriceRuleViolation (non-crossing trade) and CancelCompletenessViolation
  {
    ExecutionRecord rec;
    rec.effective_config.rule_version = "price_time_fifo_v1";
    rec.has_clean_eof_summary = true;

    OrderCommand c1;
    c1.input_pos = 1;
    c1.biz_seq = 1;
    c1.cmd_type = CommandType::NewLimit;
    c1.order_id = "M1";
    c1.side = OrderSide::Sell;
    c1.price_ticks = 110;
    c1.qty_lots = 10;

    OrderCommand c2;
    c2.input_pos = 2;
    c2.biz_seq = 2;
    c2.cmd_type = CommandType::NewLimit;
    c2.order_id = "T1";
    c2.side = OrderSide::Buy;
    c2.price_ticks = 100; // Does NOT cross Sell@110!
    c2.qty_lots = 5;

    OrderCommand c3;
    c3.input_pos = 3;
    c3.biz_seq = 3;
    c3.cmd_type = CommandType::Cancel;
    c3.order_id = "M1";

    rec.actual_consumed_sequence = {c1, c2, c3};
    rec.end_markers = {
        CommandEndMarker{1, 1, CommandEndStatus::Completed, 1, "ok"},
        CommandEndMarker{2, 2, CommandEndStatus::Completed, 2, "ok"},
        CommandEndMarker{3, 3, CommandEndStatus::Completed, 0, "ok"}, // Completed Cancel with 0 OrderCancelled events!
    };

    TraceEvent ev1;
    ev1.run_side = RunSide::Candidate;
    ev1.input_pos = 1;
    ev1.biz_seq = 1;
    ev1.output_ordinal = 1;
    ev1.event_kind = TraceEventKind::OrderAccepted;
    ev1.subject_order_id = "M1";
    ev1.price_ticks = 110;
    ev1.qty_lots = 10;

    TraceEvent ev2;
    ev2.run_side = RunSide::Candidate;
    ev2.input_pos = 2;
    ev2.biz_seq = 2;
    ev2.output_ordinal = 1;
    ev2.event_kind = TraceEventKind::OrderAccepted;
    ev2.subject_order_id = "T1";
    ev2.price_ticks = 100;
    ev2.qty_lots = 5;

    TraceEvent ev3;
    ev3.run_side = RunSide::Candidate;
    ev3.input_pos = 2;
    ev3.biz_seq = 2;
    ev3.output_ordinal = 2;
    ev3.event_kind = TraceEventKind::Trade;
    ev3.subject_order_id = "T1";
    ev3.counterparty_order_id = "M1";
    ev3.price_ticks = 110;
    ev3.qty_lots = 5;

    rec.events = {ev1, ev2, ev3};

    OrderBookInvariantsEvaluator evaluator;
    const auto eval = evaluator.Evaluate(rec, {});
    bool saw_price_violation = false;
    bool saw_cancel_violation = false;
    for (const auto& v : eval.violations) {
      if (v.kind == InvariantViolationKind::PriceRuleViolation) saw_price_violation = true;
      if (v.kind == InvariantViolationKind::CancelCompletenessViolation) saw_cancel_violation = true;
    }
    CHECK(saw_price_violation);
    CHECK(saw_cancel_violation);
  }

  // 3. BridgeOrderBookReport maps baseline-incomplete/unknown slot to "missing_baseline" (not "missing_candidate")
  {
    ReportModel ob;
    ob.case_id = "base_trunc_slot";
    ob.attribution_status = AttributionStatus::InsufficientEvidence;
    AlignedSlot slot;
    slot.input_pos = 1;
    slot.slot_status = SlotStatus::IncompleteOrUnknown;
    slot.baseline_cmd = std::nullopt;
    OrderCommand cand_cmd;
    cand_cmd.input_pos = 1;
    cand_cmd.biz_seq = 1;
    cand_cmd.order_id = "C1";
    slot.candidate_cmd = cand_cmd;
    slot.candidate_end_marker = CommandEndMarker{1, 1, CommandEndStatus::Completed, 0, "ok"};
    ob.aligned_slots.push_back(slot);

    const DiffReport bridged = BridgeOrderBookReport(ob, "orderbook");
    REQUIRE(bridged.records.size() == 1);
    CHECK(bridged.records[0].status == "missing_baseline");
  }
}

#if REPLAYDELTA_HAS_RECOVERY
TEST_CASE("Stage 2B coverage: JournalStore null guard and RecoveryCoordinator fencing/corruption checks", "[orderbook_recovery]") {
  const auto tmp = make_temp_dir("rec_hardening");
  std::string err;

  // 1. Unopened JournalStore fails cleanly with "JournalStore is not open" on every method
  {
    JournalStore js;
    RecoveryMeta meta;
    std::optional<CommittedJournalEvent> ev;
    std::vector<CommittedJournalEvent> events;
    std::string integrity;
    CHECK_FALSE(js.LoadMeta(meta, err));
    CHECK(err.find("not open") != std::string::npos);
    CHECK_FALSE(js.BeginImmediate(err));
    CHECK(err.find("not open") != std::string::npos);
    CHECK_FALSE(js.FindEventByRequestKey("k", ev, err));
    CHECK(err.find("not open") != std::string::npos);
    CHECK_FALSE(js.LoadAllEvents(events, err));
    CHECK(err.find("not open") != std::string::npos);
    CHECK_FALSE(js.IntegrityCheck(integrity, err));
    CHECK(err.find("not open") != std::string::npos);
  }

  // 2. RecoveryCoordinator pre-open guards and fenced-state rejection (including ExportCommittedToMcap)
  {
    RecoveryCoordinator coord;
    OrderCommand cmd;
    cmd.input_pos = 1;
    cmd.biz_seq = 1;
    cmd.cmd_type = CommandType::NewLimit;
    cmd.order_id = "O1";
    cmd.side = OrderSide::Buy;
    cmd.price_ticks = 100;
    cmd.qty_lots = 10;

    uint64_t cp_seq = 0;
    CHECK_FALSE(coord.TakeCheckpoint(cp_seq, err));
    CHECK(coord.SubmitCommand("req-0", cmd).status == SubmitStatus::StoreError);
    CHECK_FALSE(coord.ExportCommittedToMcap(tmp / "unopened.mcap", "rd/orders", err));

    // Open & recover cleanly, then trigger commit failure to fence the coordinator
    const auto db_fence = tmp / "fence.db";
    RecoverySummary sum;
    REQUIRE(coord.OpenAndRecover(db_fence, sum, err));
    CHECK_FALSE(coord.IsFenced());

    SubmitHooks fail_hook;
    fail_hook.force_commit_failure = true;
    const SubmitOutcome failed = coord.SubmitCommand("req-fail", cmd, RunSide::Baseline, fail_hook);
    CHECK(failed.status == SubmitStatus::CommitFailedRetryable);
    CHECK(coord.IsFenced());

    // While fenced, SubmitCommand, TakeCheckpoint, and ExportCommittedToMcap MUST all fail cleanly
    CHECK(coord.SubmitCommand("req-after", cmd).status == SubmitStatus::FencedRecoveryRequired);
    CHECK_FALSE(coord.TakeCheckpoint(cp_seq, err));
    CHECK_FALSE(coord.ExportCommittedToMcap(tmp / "fenced.mcap", "rd/orders", err));
    CHECK(err.find("fenced") != std::string::npos);

    // Explicit RecoverFromStore clears fencing cleanly
    REQUIRE(coord.RecoverFromStore(sum, err));
    CHECK_FALSE(coord.IsFenced());
  }

  // 3. Corrupt checkpoint state_sha256 fails OpenAndRecover cleanly
  {
    const auto db_sha = tmp / "bad_sha.db";
    {
      JournalStore js;
      REQUIRE(js.Open(db_sha, err));
      REQUIRE(js.BeginImmediate(err));
      StoredCheckpoint cp;
      cp.checkpoint_seq = 1;
      cp.schema_version = std::string(kOrderBookSnapshotSchemaVersion);
      cp.rule_version = "price_time_fifo_v1";
      cp.engine_version = "reference_book_v2";
      cp.state_blob = "{}";
      cp.state_sha256 = std::string(64, '0'); // Wrong digest!
      REQUIRE(js.SaveCheckpointAndAdvanceMeta(cp, err));
      REQUIRE(js.Commit(err));
    }
    RecoveryCoordinator coord;
    RecoverySummary sum;
    CHECK_FALSE(coord.OpenAndRecover(db_sha, sum, err));
    CHECK(err.find("SnapshotCorrupted") != std::string::npos);
  }

  // 4. Incompatible checkpoint schema_version fails OpenAndRecover cleanly
  {
    const auto db_schema = tmp / "bad_schema.db";
    {
      JournalStore js;
      REQUIRE(js.Open(db_schema, err));
      REQUIRE(js.BeginImmediate(err));
      StoredCheckpoint cp;
      cp.checkpoint_seq = 1;
      cp.schema_version = "rd.snapshot.v999";
      cp.rule_version = "price_time_fifo_v1";
      cp.engine_version = "reference_book_v2";
      cp.state_blob = "{}";
      cp.state_sha256 = std::string(64, 'a');
      REQUIRE(js.SaveCheckpointAndAdvanceMeta(cp, err));
      REQUIRE(js.Commit(err));
    }
    RecoveryCoordinator coord;
    RecoverySummary sum;
    CHECK_FALSE(coord.OpenAndRecover(db_schema, sum, err));
    CHECK(err.find("SnapshotIncompatible") != std::string::npos);
  }

  // 5. WAL sequence gap (seq 1 -> seq 3) fails OpenAndRecover cleanly
  {
    const auto db_gap = tmp / "wal_gap.db";
    {
      RecoveryCoordinator seed;
      RecoverySummary sum;
      REQUIRE(seed.OpenAndRecover(db_gap, sum, err));
      OrderCommand c1;
      c1.input_pos = 1;
      c1.biz_seq = 1;
      c1.cmd_type = CommandType::NewLimit;
      c1.order_id = "G1";
      c1.side = OrderSide::Buy;
      c1.price_ticks = 100;
      c1.qty_lots = 5;
      REQUIRE(seed.SubmitCommand("gap-1", c1).status == SubmitStatus::Committed);
    }
    {
      JournalStore js;
      REQUIRE(js.Open(db_gap, err));
      std::vector<CommittedJournalEvent> existing;
      REQUIRE(js.LoadAllEvents(existing, err));
      REQUIRE(existing.size() == 1);

      CommittedJournalEvent gap_ev = existing[0];
      gap_ev.seq = 3; // Skip seq 2!
      gap_ev.request_key = "gap-3";
      REQUIRE(js.BeginImmediate(err));
      REQUIRE(js.InsertEventAndAdvanceMeta(gap_ev, err));
      REQUIRE(js.Commit(err));
    }
    RecoveryCoordinator coord;
    RecoverySummary sum;
    CHECK_FALSE(coord.OpenAndRecover(db_gap, sum, err));
    CHECK(err.find("sequence gap") != std::string::npos);
  }

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
}
#endif
