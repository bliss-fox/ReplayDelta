#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include <string>
#include <vector>

using namespace replaydelta::core;
using namespace replaydelta::adapters::orderbook;
using namespace replaydelta::tests;

namespace {

OrderCommand make_new_limit(uint64_t pos,
                            uint64_t biz_seq,
                            std::string id,
                            OrderSide side,
                            int64_t px,
                            int64_t qty) {
  OrderCommand cmd;
  cmd.input_pos = pos;
  cmd.biz_seq = biz_seq;
  cmd.order_id = std::move(id);
  cmd.cmd_type = CommandType::NewLimit;
  cmd.side = side;
  cmd.price_ticks = px;
  cmd.qty_lots = qty;
  cmd.raw_log_ns = pos * 100;
  cmd.raw_mcap_seq = static_cast<uint32_t>(pos);
  cmd.raw_locator = "inv.mcap#channel=rd/orders,seq=" + std::to_string(pos) +
                    ",log_ns=" + std::to_string(cmd.raw_log_ns) +
                    ",file_ord=" + std::to_string(pos - 1);
  return cmd;
}

OrderCommand make_cancel(uint64_t pos, uint64_t biz_seq, std::string target_id) {
  OrderCommand cmd;
  cmd.input_pos = pos;
  cmd.biz_seq = biz_seq;
  cmd.order_id = std::move(target_id);
  cmd.cmd_type = CommandType::Cancel;
  cmd.side = OrderSide::None;
  cmd.price_ticks = 0;
  cmd.qty_lots = 0;
  cmd.raw_log_ns = pos * 100;
  cmd.raw_mcap_seq = static_cast<uint32_t>(pos);
  cmd.raw_locator = "inv.mcap#channel=rd/orders,seq=" + std::to_string(pos) +
                    ",log_ns=" + std::to_string(cmd.raw_log_ns) +
                    ",file_ord=" + std::to_string(pos - 1);
  return cmd;
}

TraceEvent make_trade(uint64_t pos,
                      uint32_t ord,
                      uint64_t biz_seq,
                      std::string taker,
                      std::string maker,
                      int64_t px,
                      int64_t qty) {
  TraceEvent ev;
  ev.run_side = RunSide::Candidate;
  ev.input_pos = pos;
  ev.output_ordinal = ord;
  ev.biz_seq = biz_seq;
  ev.event_kind = TraceEventKind::Trade;
  ev.subject_order_id = std::move(taker);
  ev.counterparty_order_id = std::move(maker);
  ev.price_ticks = px;
  ev.qty_lots = qty;
  ev.raw_locator = "exec.jsonl#line=10,input_pos=" + std::to_string(pos) +
                   ",output_ordinal=" + std::to_string(ord);
  return ev;
}

ExecutionRecord make_base_exec(std::vector<OrderCommand> cmds) {
  ExecutionRecord rec;
  rec.schema_version = std::string(kExecSchemaVersion);
  rec.case_id = "inv_test";
  rec.input_sha256 = std::string(64, '1');
  rec.mcap_read_ok = true;
  rec.has_clean_eof_summary = true;
  rec.actual_consumed_sequence = std::move(cmds);
  for (const auto& c : rec.actual_consumed_sequence) {
    rec.end_markers.push_back(CommandEndMarker{c.input_pos, c.biz_seq, CommandEndStatus::Completed, 0, "ok"});
  }
  StateSample eor;
  eor.sample_point = SamplePoint::EndOfRun;
  eor.after_input_pos = rec.actual_consumed_sequence.empty()
                            ? 0
                            : rec.actual_consumed_sequence.back().input_pos;
  eor.visibility_scope = VisibilityScope::FullQueueOrder;
  rec.state_samples.push_back(std::move(eor));
  return rec;
}

const OrderAccounting* find_accounting(const InvariantEvaluationResult& res,
                                       std::string_view order_id) {
  for (const auto& a : res.order_accountings) {
    if (a.order_id == order_id) {
      return &a;
    }
  }
  return nullptr;
}

bool has_violation_kind(const InvariantEvaluationResult& res, InvariantViolationKind kind) {
  for (const auto& v : res.violations) {
    if (v.kind == kind) {
      return true;
    }
  }
  return false;
}

} // namespace

TEST_CASE("OrderBookInvariantsEvaluator enforces dual conservation and raw_open_qty note", "[invariants]") {
  ExecutionRecord rec = make_base_exec({
      make_new_limit(1, 1, "A", OrderSide::Buy, 100, 10),
      make_new_limit(2, 2, "S1", OrderSide::Sell, 100, 4),
      make_cancel(3, 3, "A"),
  });
  rec.events.push_back(make_trade(2, 0, 2, "S1", "A", 100, 4));
  rec.end_markers[1].emitted_event_count = 1;

  TraceEvent cancel_ev;
  cancel_ev.run_side = RunSide::Candidate;
  cancel_ev.input_pos = 3;
  cancel_ev.output_ordinal = 0;
  cancel_ev.biz_seq = 3;
  cancel_ev.event_kind = TraceEventKind::OrderCancelled;
  cancel_ev.subject_order_id = "A";
  cancel_ev.price_ticks = 100;
  cancel_ev.qty_lots = 6;
  rec.events.push_back(cancel_ev);
  rec.end_markers[2].emitted_event_count = 1;

  // Dual check satisfied even though raw_open_qty == 6.
  rec.state_samples[0].reported_active_qty_by_order = {{"A", 0}, {"S1", 0}};
  rec.state_samples[0].raw_open_qty_by_order = {{"A", 6}, {"S1", 0}};
  rec.order_reported_active_qty = rec.state_samples[0].reported_active_qty_by_order;
  rec.order_raw_open_qty = rec.state_samples[0].raw_open_qty_by_order;

  OrderBookInvariantsEvaluator eval;
  const InvariantEvaluationResult ok_res = eval.Evaluate(rec, {});
  CHECK(ok_res.violations.empty());
  const auto* acct_a = find_accounting(ok_res, "A");
  REQUIRE(acct_a != nullptr);
  CHECK(acct_a->conservation_status == ConservationStatus::Satisfied);
  CHECK(acct_a->raw_open_qty == 6);
  CHECK(acct_a->reported_active_qty == 0);
  CHECK(acct_a->independent_active_qty == 0);
  CHECK_FALSE(acct_a->mapping_discrepancy_note.empty());

  // Now misreport reported_active_qty = 6 -> ConservationViolation.
  rec.state_samples[0].reported_active_qty_by_order["A"] = 6;
  rec.order_reported_active_qty["A"] = 6;
  const InvariantEvaluationResult bad_res = eval.Evaluate(rec, {});
  CHECK(has_violation_kind(bad_res, InvariantViolationKind::ConservationViolation));
  const auto* bad_a = find_accounting(bad_res, "A");
  REQUIRE(bad_a != nullptr);
  CHECK(bad_a->conservation_status == ConservationStatus::Violated);
}

TEST_CASE("OrderBookInvariantsEvaluator protects incomplete runs as Indeterminate without false violations",
          "[invariants]") {
  ExecutionRecord rec = make_base_exec({
      make_new_limit(1, 1, "A", OrderSide::Buy, 100, 10),
      make_new_limit(2, 2, "B", OrderSide::Buy, 100, 10),
      make_new_limit(3, 3, "S1", OrderSide::Sell, 100, 10),
  });
  rec.has_clean_eof_summary = false;
  rec.state_samples.clear();
  rec.end_markers.pop_back(); // S1#3 missing CommandEndMarker
  rec.events.push_back(make_trade(3, 0, 3, "S1", "A", 100, 10));

  const std::vector<UnknownSpan> spans = {
      UnknownSpan{"UNK-001", "Candidate", 3, 4, UnknownReason::MissingEndMarker, "truncated", "loc"}};

  OrderBookInvariantsEvaluator eval;
  const InvariantEvaluationResult res = eval.Evaluate(rec, spans);
  CHECK(res.violations.empty());
  REQUIRE(res.order_accountings.size() == 3);
  for (const auto& acct : res.order_accountings) {
    CHECK(acct.conservation_status == ConservationStatus::Indeterminate);
  }
  const auto* s1 = find_accounting(res, "S1");
  REQUIRE(s1 != nullptr);
  CHECK_FALSE(s1->accepted);
  CHECK(s1->conservation_status == ConservationStatus::Indeterminate);
}

TEST_CASE("OrderBookInvariantsEvaluator catches missing OrderCancelled anti-cheat", "[invariants]") {
  ExecutionRecord rec = make_base_exec({
      make_new_limit(1, 1, "A", OrderSide::Buy, 100, 10),
      make_new_limit(2, 2, "S1", OrderSide::Sell, 100, 4),
      make_cancel(3, 3, "A"),
  });
  rec.events.push_back(make_trade(2, 0, 2, "S1", "A", 100, 4));
  rec.end_markers[1].emitted_event_count = 1;
  // Intentionally omit OrderCancelled at pos 3 while claiming Cancel completed and reported_active_qty=0
  rec.state_samples[0].reported_active_qty_by_order = {{"A", 0}, {"S1", 0}};
  rec.state_samples[0].raw_open_qty_by_order = {{"A", 0}, {"S1", 0}};
  rec.order_reported_active_qty = rec.state_samples[0].reported_active_qty_by_order;
  rec.order_raw_open_qty = rec.state_samples[0].raw_open_qty_by_order;

  OrderBookInvariantsEvaluator eval;
  const InvariantEvaluationResult res = eval.Evaluate(rec, {});
  CHECK(has_violation_kind(res, InvariantViolationKind::CancelCompletenessViolation));
  CHECK(has_violation_kind(res, InvariantViolationKind::ConservationViolation));
  const auto* acct_a = find_accounting(res, "A");
  REQUIRE(acct_a != nullptr);
  CHECK_FALSE(acct_a->cancel_completeness_ok);
  CHECK(acct_a->conservation_status == ConservationStatus::Violated);
}

TEST_CASE("OrderBookInvariantsEvaluator detects PriceRuleViolation, FifoPriorityViolation, and safe UnexpectedBookState",
          "[invariants]") {
  OrderBookInvariantsEvaluator eval;

  // 1. PriceRuleViolation (trade price != maker resting limit price)
  {
    ExecutionRecord rec = make_base_exec({
        make_new_limit(1, 1, "A", OrderSide::Buy, 100, 10),
        make_new_limit(2, 2, "S1", OrderSide::Sell, 95, 10),
    });
    rec.events.push_back(make_trade(2, 0, 2, "S1", "A", 95, 10));
    rec.end_markers[1].emitted_event_count = 1;
    rec.state_samples[0].reported_active_qty_by_order = {{"A", 0}, {"S1", 0}};
    rec.order_reported_active_qty = rec.state_samples[0].reported_active_qty_by_order;

    const InvariantEvaluationResult res = eval.Evaluate(rec, {});
    CHECK(has_violation_kind(res, InvariantViolationKind::PriceRuleViolation));
  }

  // 2. FifoPriorityViolation (B#2 matched ahead of earlier A#1 at same price)
  {
    ExecutionRecord rec = make_base_exec({
        make_new_limit(1, 1, "A", OrderSide::Buy, 100, 10),
        make_new_limit(2, 2, "B", OrderSide::Buy, 100, 10),
        make_new_limit(3, 3, "S1", OrderSide::Sell, 100, 10),
    });
    rec.events.push_back(make_trade(3, 0, 3, "S1", "B", 100, 10));
    rec.end_markers[2].emitted_event_count = 1;
    rec.state_samples[0].reported_active_qty_by_order = {{"A", 10}, {"B", 0}, {"S1", 0}};
    rec.order_reported_active_qty = rec.state_samples[0].reported_active_qty_by_order;

    const InvariantEvaluationResult res = eval.Evaluate(rec, {});
    CHECK(has_violation_kind(res, InvariantViolationKind::FifoPriorityViolation));
  }

  // 3. UnexpectedBookState on unknown maker/taker or unknown OrderCancelled (must not throw)
  {
    ExecutionRecord rec = make_base_exec({
        make_new_limit(1, 1, "S1", OrderSide::Sell, 100, 10),
        make_cancel(2, 2, "GHOST"),
    });
    rec.events.push_back(make_trade(1, 0, 1, "S1", "UNKNOWN_MAKER", 100, 10));
    TraceEvent bad_cancel;
    bad_cancel.run_side = RunSide::Baseline;
    bad_cancel.input_pos = 2;
    bad_cancel.output_ordinal = 0;
    bad_cancel.biz_seq = 2;
    bad_cancel.event_kind = TraceEventKind::OrderCancelled;
    bad_cancel.subject_order_id = "GHOST";
    bad_cancel.qty_lots = 1;
    rec.events.push_back(bad_cancel);

    const InvariantEvaluationResult res = eval.Evaluate(rec, {});
    CHECK(has_violation_kind(res, InvariantViolationKind::UnexpectedBookState));
  }
}

TEST_CASE("VerdictEngine normalizes run_side for silent zero-event ConservationViolation on Candidate",
          "[invariants]") {
  const OrderCommand cmd_a = make_new_limit(1, 1, "A", OrderSide::Buy, 100, 10);

  ExecutionRecord base = make_base_exec({cmd_a});
  base.case_id = "silent_cand_violation";
  base.build_info = make_test_build_info("liquibook_v2");
  base.effective_config.engine_id = "liquibook_v2";
  base.effective_config.read_order = ReadOrder::BizSeqOrder;
  base.state_samples[0].total_bid_qty = 10;
  base.state_samples[0].bid_queue_levels = {
      PriceLevelSnapshot{100, 10, {RestingOrderEntry{"A", 1, 10}}}};
  base.state_samples[0].reported_active_qty_by_order = {{"A", 10}};
  base.state_samples[0].raw_open_qty_by_order = {{"A", 10}};
  base.order_reported_active_qty = {{"A", 10}};
  base.order_raw_open_qty = {{"A", 10}};

  ExecutionRecord cand = base;
  // Zero TraceEvents emitted; Candidate silently misreports reported_active_qty=5.
  cand.state_samples[0].reported_active_qty_by_order = {{"A", 5}};
  cand.order_reported_active_qty = {{"A", 5}};

  CaseManifest manifest;
  manifest.schema_version = std::string(kCaseSchemaVersion);
  manifest.case_id = "silent_cand_violation";
  manifest.initial_state_kind = InitialStateKind::EmptyBook;
  manifest.input_archive_path = "inv.mcap";
  manifest.input_sha256 = std::string(64, '1');
  manifest.input_channel = "rd/orders";
  manifest.input_codec = InputCodec::RdOrderMcapV1;
  manifest.baseline_spec = base.effective_config;
  manifest.candidate_spec = cand.effective_config;

  OrderBookInvariantsEvaluator evaluator;
  VerdictEngine verdict_engine;
  const ReportModel model = verdict_engine.Evaluate(manifest, base, cand, evaluator);

  CHECK(model.attribution_status == AttributionStatus::SingleBuildViolatedInvariant);
  CHECK(model.exit_code == 14);
  CHECK_FALSE(model.first_observable_diff.has_value());
  CHECK(model.baseline_violations.empty());
  REQUIRE(model.candidate_violations.size() == 1);
  CHECK(model.candidate_violations[0].kind == InvariantViolationKind::ConservationViolation);
  CHECK(model.candidate_violations[0].run_side == RunSide::Candidate);
}
