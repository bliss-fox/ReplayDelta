#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include <string>
#include <vector>

using namespace replaydelta::core;
using namespace replaydelta::adapters::orderbook;
using namespace replaydelta::tests;

namespace {

OrderCommand make_cmd(uint64_t pos,
                      uint64_t biz_seq,
                      std::string id,
                      OrderSide side,
                      int64_t price,
                      int64_t qty) {
  OrderCommand cmd;
  cmd.input_pos = pos;
  cmd.biz_seq = biz_seq;
  cmd.order_id = std::move(id);
  cmd.cmd_type = CommandType::NewLimit;
  cmd.side = side;
  cmd.price_ticks = price;
  cmd.qty_lots = qty;
  cmd.raw_log_ns = biz_seq * 100;
  cmd.raw_mcap_seq = static_cast<uint32_t>(biz_seq);
  cmd.raw_locator = "synthetic.mcap#channel=rd/orders,seq=" + std::to_string(biz_seq) +
                    ",log_ns=" + std::to_string(cmd.raw_log_ns) +
                    ",file_ord=" + std::to_string(pos - 1);
  return cmd;
}

ExecutionRecord make_clean_record(RunSide run_side,
                                  const std::vector<OrderCommand>& cmds,
                                  VisibilityScope scope = VisibilityScope::FullQueueOrder) {
  ExecutionRecord rec;
  rec.schema_version = std::string(kExecSchemaVersion);
  rec.case_id = "unit_case";
  rec.input_sha256 = std::string(64, 'a');
  rec.build_info = make_test_build_info("reference_book");
  rec.effective_config.engine_id = "reference_book";
  rec.effective_config.read_order = ReadOrder::BizSeqOrder;
  rec.effective_config.sample_full_queue = (scope == VisibilityScope::FullQueueOrder);
  rec.mcap_read_ok = true;
  rec.has_clean_eof_summary = true;
  rec.actual_consumed_sequence = cmds;
  for (const auto& c : cmds) {
    rec.end_markers.push_back(CommandEndMarker{c.input_pos, c.biz_seq, CommandEndStatus::Completed, 0, "ok"});
    rec.order_reported_active_qty[c.order_id] = c.qty_lots;
    rec.order_raw_open_qty[c.order_id] = c.qty_lots;
  }
  (void)run_side;
  StateSample sample;
  sample.sample_point = SamplePoint::EndOfRun;
  sample.after_input_pos = cmds.empty() ? 0 : cmds.back().input_pos;
  sample.visibility_scope = scope;
  sample.reported_active_qty_by_order = rec.order_reported_active_qty;
  sample.raw_open_qty_by_order = rec.order_raw_open_qty;
  rec.state_samples.push_back(std::move(sample));
  return rec;
}

CaseManifest make_unit_manifest() {
  CaseManifest m;
  m.schema_version = std::string(kCaseSchemaVersion);
  m.case_id = "unit_case";
  m.initial_state_kind = InitialStateKind::EmptyBook;
  m.input_archive_path = "synthetic.mcap";
  m.input_sha256 = std::string(64, 'a');
  m.input_channel = "rd/orders";
  m.input_codec = InputCodec::RdOrderMcapV1;
  m.baseline_spec.engine_id = "reference_book";
  m.baseline_spec.read_order = ReadOrder::BizSeqOrder;
  m.candidate_spec = m.baseline_spec;
  return m;
}

} // namespace

TEST_CASE("ExecutionStreamWriter and ExecutionStreamReader handle roundtrip, truncated tail, and mid-stream corruption",
          "[alignment]") {
  TempDir tmp;
  const auto stream_path = tmp.child("exec_baseline.jsonl");

  ExecutionRecord hdr;
  hdr.schema_version = std::string(kExecSchemaVersion);
  hdr.case_id = "stream_test";
  hdr.input_sha256 = std::string(64, '0');
  hdr.build_info = make_test_build_info("liquibook_v2");
  hdr.effective_config.engine_id = "liquibook_v2";
  hdr.effective_config.read_order = ReadOrder::BizSeqOrder;

  const OrderCommand cmd1 = make_cmd(1, 1, "A", OrderSide::Buy, 100, 10);
  const OrderCommand cmd2 = make_cmd(2, 2, "S1", OrderSide::Sell, 100, 10);

  TraceEvent ev;
  ev.run_side = RunSide::Baseline;
  ev.input_pos = 2;
  ev.output_ordinal = 0;
  ev.biz_seq = 2;
  ev.event_kind = TraceEventKind::Trade;
  ev.subject_order_id = "S1";
  ev.counterparty_order_id = "A";
  ev.price_ticks = 100;
  ev.qty_lots = 10;

  StateSample eor;
  eor.sample_point = SamplePoint::EndOfRun;
  eor.after_input_pos = 2;
  eor.visibility_scope = VisibilityScope::FullQueueOrder;
  eor.reported_active_qty_by_order = {{"A", 0}, {"S1", 0}};
  eor.raw_open_qty_by_order = {{"A", 0}, {"S1", 0}};

  {
    ExecutionStreamWriter writer(stream_path);
    REQUIRE(writer.IsOpen());
    writer.WriteRunHeader(hdr);
    writer.WriteConsumedCommand(cmd1);
    writer.WriteCommandEndMarker(CommandEndMarker{1, 1, CommandEndStatus::Completed, 0, "ok"});
    writer.WriteConsumedCommand(cmd2);
    writer.WriteTraceEvent(ev);
    writer.WriteCommandEndMarker(CommandEndMarker{2, 2, CommandEndStatus::Completed, 1, "ok"});
    writer.WriteEndOfRun(eor);
    REQUIRE(writer.LastError().empty());
  }

  ExecutionRecord parsed;
  std::string err;
  REQUIRE(ExecutionStreamReader::Read(stream_path, parsed, err));
  CHECK(parsed.mcap_read_ok);
  CHECK(parsed.has_clean_eof_summary);
  CHECK_FALSE(parsed.has_truncated_tail);
  REQUIRE(parsed.actual_consumed_sequence.size() == 2);
  REQUIRE(parsed.events.size() == 1);
  CHECK(parsed.events[0].raw_locator.find("exec_baseline.jsonl#line=") == 0);
  CHECK(parsed.events[0].raw_locator.find("input_pos=2,output_ordinal=0") != std::string::npos);
  CHECK(parsed.order_reported_active_qty.at("A") == 0);
  CHECK(parsed.order_raw_open_qty.at("S1") == 0);

  // Truncated tail without EndOfRun: drop partial line and preserve prefix.
  const auto trunc_path = tmp.child("exec_trunc.jsonl");
  {
    ExecutionStreamWriter writer(trunc_path);
    REQUIRE(writer.IsOpen());
    writer.WriteRunHeader(hdr);
    writer.WriteConsumedCommand(cmd1);
    writer.WriteCommandEndMarker(CommandEndMarker{1, 1, CommandEndStatus::Completed, 0, "ok"});
    writer.WriteConsumedCommand(cmd2);
    writer.WriteTraceEvent(ev);
  }
  write_text_file(trunc_path, read_text_file(trunc_path) + "{\"record_type\":\"CommandEndMar");

  ExecutionRecord trunc_parsed;
  REQUIRE(ExecutionStreamReader::Read(trunc_path, trunc_parsed, err));
  CHECK(trunc_parsed.has_truncated_tail);
  CHECK_FALSE(trunc_parsed.has_clean_eof_summary);
  CHECK(trunc_parsed.actual_consumed_sequence.size() == 2);
  CHECK(trunc_parsed.end_markers.size() == 1);
  CHECK(trunc_parsed.events.size() == 1);

  // Corrupted line in the middle must fail.
  const auto corrupt_path = tmp.child("exec_corrupt_mid.jsonl");
  write_text_file(corrupt_path,
                  "{\"record_type\":\"RunHeader\",\"schema_version\":\"rd.exec.v1\",\"case_id\":\"x\",\"input_sha256\":\"" +
                      std::string(64, '0') + "\",\"build_info\":" + to_json(hdr.build_info).dump() +
                      ",\"effective_config\":" + to_json(hdr.effective_config).dump() + "}\n" +
                      "{not_valid_json\n" +
                      "{\"record_type\":\"ReadDiagnostic\",\"mcap_read_ok\":true,\"mcap_read_error\":\"\"}\n");
  ExecutionRecord bad_parsed;
  CHECK_FALSE(ExecutionStreamReader::Read(corrupt_path, bad_parsed, err));
}

TEST_CASE("TraceAligner distinguishes ValidZeroOutput, MissingEndMarker merged UnknownSpan, and clean unequal lengths",
          "[alignment]") {
  const std::vector<OrderCommand> four_cmds = {
      make_cmd(1, 1, "A", OrderSide::Buy, 100, 10),
      make_cmd(2, 2, "B", OrderSide::Buy, 100, 10),
      make_cmd(3, 3, "S1", OrderSide::Sell, 100, 10),
      make_cmd(4, 4, "S2", OrderSide::Sell, 100, 10),
  };

  // 1. ValidZeroOutput on commands 1 & 2, MissingEndMarker + missing pos 4 on Candidate -> merged [3..4]
  ExecutionRecord base = make_clean_record(RunSide::Baseline, four_cmds);
  ExecutionRecord cand = make_clean_record(RunSide::Candidate, {four_cmds[0], four_cmds[1], four_cmds[2]});
  cand.has_clean_eof_summary = false;
  cand.state_samples.clear();
  cand.end_markers.pop_back(); // missing marker at pos 3

  TraceAligner aligner;
  const AlignmentResult aligned_trunc = aligner.Align(base, cand);
  CHECK(aligned_trunc.observed_prefix_start == 1);
  CHECK(aligned_trunc.observed_prefix_end == 2);
  REQUIRE(aligned_trunc.aligned_slots.size() == 4);
  CHECK(aligned_trunc.aligned_slots[0].valid_zero_output);
  CHECK(aligned_trunc.aligned_slots[0].slot_status == SlotStatus::ValidZeroOutput);
  CHECK(aligned_trunc.aligned_slots[1].valid_zero_output);
  CHECK(aligned_trunc.aligned_slots[2].candidate_end_marker.has_value());
  CHECK(aligned_trunc.aligned_slots[2].candidate_end_marker->end_status == CommandEndStatus::MissingEndMarker);
  REQUIRE(aligned_trunc.unknown_intervals.size() == 1);
  CHECK(aligned_trunc.unknown_intervals[0].side == "Candidate");
  CHECK(aligned_trunc.unknown_intervals[0].start_pos == 3);
  CHECK(aligned_trunc.unknown_intervals[0].end_pos == 4);
  CHECK(aligned_trunc.unknown_intervals[0].reason == UnknownReason::MissingEndMarker);

  // 2. Clean unequal lengths (exit 11) vs truncated (exit 12)
  ExecutionRecord cand_clean_short =
      make_clean_record(RunSide::Candidate, {four_cmds[0], four_cmds[1], four_cmds[2]});
  const AlignmentResult aligned_unequal = aligner.Align(base, cand_clean_short);
  CHECK(aligned_unequal.unknown_intervals.empty());
  CHECK(aligned_unequal.observed_prefix_start == 1);
  CHECK(aligned_unequal.observed_prefix_end == 4);

  const CaseManifest manifest = make_unit_manifest();
  OrderBookInvariantsEvaluator evaluator;
  VerdictEngine verdict_engine;

  const ReportModel unequal_report =
      verdict_engine.Evaluate(manifest, base, cand_clean_short, evaluator);
  CHECK(unequal_report.evidence_completeness == EvidenceCompleteness::Complete);
  CHECK(unequal_report.prefix_input_status == PrefixInputStatus::PrefixInputMismatch);
  CHECK(unequal_report.attribution_status == AttributionStatus::SuspendedInputMismatch);
  CHECK(unequal_report.exit_code == 11);
  REQUIRE(unequal_report.first_input_diff.has_value());
  CHECK(unequal_report.first_input_diff->input_pos == 4);
  CHECK(unequal_report.first_input_diff->candidate_cmd.order_id == "<EOF / missing>");

  // Now drop Candidate EndOfRun (truncated after pos 3) -> exit 12 InsufficientEvidence
  ExecutionRecord cand_trunc_after_3 = cand_clean_short;
  cand_trunc_after_3.has_clean_eof_summary = false;
  cand_trunc_after_3.state_samples.clear();
  const ReportModel trunc_report =
      verdict_engine.Evaluate(manifest, base, cand_trunc_after_3, evaluator);
  CHECK(trunc_report.evidence_completeness == EvidenceCompleteness::IncompleteEvidence);
  CHECK(trunc_report.attribution_status == AttributionStatus::InsufficientEvidence);
  CHECK(trunc_report.exit_code == 12);
  REQUIRE(trunc_report.unknown_intervals.size() == 1);
  CHECK(trunc_report.unknown_intervals[0].start_pos == 4);
  CHECK(trunc_report.unknown_intervals[0].end_pos == 4);
}

TEST_CASE("VerdictEngine classifies QueueOrderComparisonStatus accurately", "[alignment]") {
  const std::vector<OrderCommand> cmds = {
      make_cmd(1, 1, "A", OrderSide::Buy, 100, 10),
      make_cmd(2, 2, "B", OrderSide::Buy, 100, 10),
  };
  const CaseManifest manifest = make_unit_manifest();
  OrderBookInvariantsEvaluator evaluator;
  VerdictEngine verdict_engine;

  ExecutionRecord base_full = make_clean_record(RunSide::Baseline, cmds, VisibilityScope::FullQueueOrder);
  base_full.state_samples[0].total_bid_qty = 20;
  base_full.state_samples[0].bid_queue_levels = {
      PriceLevelSnapshot{100, 20, {RestingOrderEntry{"A", 1, 10}, RestingOrderEntry{"B", 2, 10}}}};

  ExecutionRecord cand_totals = make_clean_record(RunSide::Candidate, cmds, VisibilityScope::TotalsOnly);
  cand_totals.state_samples[0].total_bid_qty = 20;

  const ReportModel totals_report = verdict_engine.Evaluate(manifest, base_full, cand_totals, evaluator);
  CHECK(totals_report.queue_order_comparison_status == QueueOrderComparisonStatus::UnknownTotalsOnly);
  CHECK(totals_report.exit_code == 0);

  ExecutionRecord cand_matched = make_clean_record(RunSide::Candidate, cmds, VisibilityScope::FullQueueOrder);
  cand_matched.state_samples[0].total_bid_qty = 20;
  cand_matched.state_samples[0].bid_queue_levels = base_full.state_samples[0].bid_queue_levels;
  const ReportModel matched_report = verdict_engine.Evaluate(manifest, base_full, cand_matched, evaluator);
  CHECK(matched_report.queue_order_comparison_status == QueueOrderComparisonStatus::Matched);
  CHECK(matched_report.exit_code == 0);

  ExecutionRecord cand_diverged = make_clean_record(RunSide::Candidate, cmds, VisibilityScope::FullQueueOrder);
  cand_diverged.state_samples[0].total_bid_qty = 20;
  cand_diverged.state_samples[0].bid_queue_levels = {
      PriceLevelSnapshot{100, 20, {RestingOrderEntry{"B", 2, 10}, RestingOrderEntry{"A", 1, 10}}}};
  const ReportModel diverged_report = verdict_engine.Evaluate(manifest, base_full, cand_diverged, evaluator);
  CHECK(diverged_report.queue_order_comparison_status == QueueOrderComparisonStatus::Diverged);
  CHECK(diverged_report.attribution_status == AttributionStatus::ComparableDivergence);
  CHECK(diverged_report.exit_code == 10);
  REQUIRE(diverged_report.first_observable_diff.has_value());
  CHECK(diverged_report.first_observable_diff->field_name == "bid_queue_levels");

  ExecutionRecord cand_no_eor = make_clean_record(RunSide::Candidate, cmds, VisibilityScope::FullQueueOrder);
  cand_no_eor.has_clean_eof_summary = false;
  cand_no_eor.state_samples.clear();
  const ReportModel not_sampled_report = verdict_engine.Evaluate(manifest, base_full, cand_no_eor, evaluator);
  CHECK(not_sampled_report.queue_order_comparison_status == QueueOrderComparisonStatus::NotSampled);
}
