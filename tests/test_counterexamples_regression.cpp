#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include <string>
#include <vector>

using namespace replaydelta::core;
using namespace replaydelta::io::mcap;
using namespace replaydelta::adapters::orderbook;
using namespace replaydelta::tests;

namespace {

CaseManifest make_temp_rd_manifest(const std::filesystem::path& dir,
                                   const std::string& case_id,
                                   const std::filesystem::path& mcap_path,
                                   const SideConfig& baseline_cfg,
                                   const SideConfig& candidate_cfg) {
  std::string err;
  const auto hash = sha256_file_hex(mcap_path, err);
  REQUIRE(hash.has_value());

  CaseManifest m;
  m.schema_version = std::string(kCaseSchemaVersion);
  m.case_id = case_id;
  m.initial_state_kind = InitialStateKind::EmptyBook;
  m.input_archive_path = mcap_path.filename().string();
  m.input_sha256 = *hash;
  m.input_channel = "rd/orders";
  m.input_codec = InputCodec::RdOrderMcapV1;
  m.baseline_spec = baseline_cfg;
  m.candidate_spec = candidate_cfg;
  m.resolved_input_path = mcap_path;

  const auto case_json = dir / (case_id + ".json");
  write_text_file(case_json, to_json(m).dump(2) + "\n");
  CaseManifest loaded;
  REQUIRE(load_case_manifest(case_json, loaded, err));
  return loaded;
}

ReportModel evaluate_in_process(const CaseManifest& manifest, const TempDir& tmp) {
  const auto b_exec = tmp.child("exec_baseline.jsonl");
  const auto c_exec = tmp.child("exec_candidate.jsonl");
  const auto b_out = run_side_in_process(manifest, RunSide::Baseline, manifest.baseline_spec, b_exec);
  const auto c_out = run_side_in_process(manifest, RunSide::Candidate, manifest.candidate_spec, c_exec);
  REQUIRE(b_out.runner_result.exit_code == 0);
  REQUIRE(c_out.runner_result.exit_code == 0);

  OrderBookInvariantsEvaluator evaluator;
  VerdictEngine verdict_engine;
  VerdictContext ctx;
  ctx.baseline_exec_path = b_exec.string();
  ctx.candidate_exec_path = c_exec.string();
  return verdict_engine.Evaluate(manifest, b_out.read_back, c_out.read_back, evaluator, ctx);
}

const OrderAccounting* find_acct(const std::vector<OrderAccounting>& accts, std::string_view id) {
  for (const auto& a : accts) {
    if (a.order_id == id) {
      return &a;
    }
  }
  return nullptr;
}

} // namespace

TEST_CASE("CE-01: FileOrder vs LogTimeOrder suspends attribution without blaming matching engine",
          "[counterexamples]") {
  TempDir tmp;
  CaseManifest manifest;
  std::string err;
  REQUIRE(load_case_manifest(case_path("four_orders_reordered/case.json"), manifest, err));

  const ReportModel model = evaluate_in_process(manifest, tmp);
  CHECK(model.comparability_verdict == ComparabilityVerdict::InputOrderMismatch);
  CHECK(model.attribution_status == AttributionStatus::SuspendedInputMismatch);
  CHECK(model.exit_code == 11);
  CHECK(model.baseline_violations.empty());
  CHECK(model.candidate_violations.empty());
  REQUIRE(model.first_input_diff.has_value());
  CHECK(model.first_input_diff->input_pos == 1);
  CHECK(model.first_input_diff->baseline_cmd.order_id == "A");
  CHECK(model.first_input_diff->candidate_cmd.order_id == "B");
  CHECK(model.first_input_diff->candidate_locator ==
        "cross.mcap#channel=example/orders,seq=2,log_ns=100,file_ord=1");
  REQUIRE(model.first_observable_diff.has_value());
  CHECK(model.first_observable_diff->input_pos == 3);
}

TEST_CASE("CE-02: Same-timestamp tie relies on BizSeqOrder rather than file or log-time traversal",
          "[counterexamples]") {
  TempDir tmp;
  const auto mcap_path = tmp.child("tie_orders.mcap");
  std::string err;
  McapFixtureOptions opts;
  opts.channel_topic = "rd/orders";
  opts.message_encoding = "application/json";
  // B#2@100 written before A#1@100 at identical log_time_ns=100.
  REQUIRE(McapFixtureWriter::WriteRdOrderMessages(
      mcap_path,
      opts,
      {
          {2, 100, 2, CommandType::NewLimit, "B", OrderSide::Buy, 100, 10},
          {1, 100, 1, CommandType::NewLimit, "A", OrderSide::Buy, 100, 10},
          {3, 200, 3, CommandType::NewLimit, "S1", OrderSide::Sell, 100, 10},
      },
      err));

  SideConfig biz_cfg;
  biz_cfg.engine_id = "liquibook_v2";
  biz_cfg.read_order = ReadOrder::BizSeqOrder;

  SideConfig log_cfg = biz_cfg;
  log_cfg.read_order = ReadOrder::LogTimeOrder;

  // Under BizSeqOrder on both sides, A#1 matches S1 (not B#2).
  const CaseManifest biz_manifest =
      make_temp_rd_manifest(tmp.path(), "ce02_biz", mcap_path, biz_cfg, biz_cfg);
  const auto biz_run = run_side_in_process(
      biz_manifest, RunSide::Baseline, biz_cfg, tmp.child("ce02_biz.jsonl"));
  REQUIRE(biz_run.read_back.events.size() == 1);
  CHECK(biz_run.read_back.events[0].event_kind == TraceEventKind::Trade);
  CHECK(biz_run.read_back.events[0].subject_order_id == "S1");
  CHECK(biz_run.read_back.events[0].counterparty_order_id == "A");

  // Comparing BizSeqOrder vs LogTimeOrder flags InputOrderMismatch (exit 11), never ComparableMatch.
  const CaseManifest cmp_manifest =
      make_temp_rd_manifest(tmp.path(), "ce02_cmp", mcap_path, biz_cfg, log_cfg);
  const ReportModel model = evaluate_in_process(cmp_manifest, tmp);
  CHECK(model.attribution_status == AttributionStatus::SuspendedInputMismatch);
  CHECK(model.exit_code == 11);
  REQUIRE(model.first_input_diff.has_value());
  CHECK(model.first_input_diff->input_pos == 1);
  CHECK(model.first_input_diff->baseline_cmd.order_id == "A");
  CHECK(model.first_input_diff->candidate_cmd.order_id == "B");
}

TEST_CASE("CE-03: Unindexed MCAP with LogTimeOrder returns UnreadableInput and merged UnknownSpan (exit 12)",
          "[counterexamples]") {
  TempDir tmp;
  CaseManifest manifest;
  std::string err;
  REQUIRE(load_case_manifest(case_path("four_orders_repeat_trunc/case_2b_noindex.json"), manifest, err));

  const ReportModel model = evaluate_in_process(manifest, tmp);
  CHECK_FALSE(model.candidate_meta.mcap_read_ok);
  CHECK(model.prefix_input_status == PrefixInputStatus::UnreadableInput);
  CHECK(model.comparability_verdict == ComparabilityVerdict::IncompleteEvidence);
  CHECK(model.attribution_status == AttributionStatus::InsufficientEvidence);
  CHECK(model.exit_code == 12);
  REQUIRE(model.unknown_intervals.size() == 1);
  CHECK(model.unknown_intervals[0].side == "Candidate");
  CHECK(model.unknown_intervals[0].start_pos == 1);
  CHECK(model.unknown_intervals[0].end_pos == 4);
  CHECK(model.unknown_intervals[0].reason == UnknownReason::NoMessageIndex);
  for (const auto& slot : model.aligned_slots) {
    CHECK_FALSE(slot.valid_zero_output);
  }
}

TEST_CASE("CE-04: Normal liquibook_v2 maps cancelled open_qty()==6 to reported_active_qty=0 and satisfies conservation",
          "[counterexamples]") {
  TempDir tmp;
  CaseManifest manifest;
  std::string err;
  REQUIRE(load_case_manifest(case_path("partial_cancel_both_wrong/case.json"), manifest, err));
  manifest.baseline_spec.fault_profile = "none";
  manifest.candidate_spec.fault_profile = "none";

  const ReportModel model = evaluate_in_process(manifest, tmp);
  CHECK(model.attribution_status == AttributionStatus::ComparableMatch);
  CHECK(model.exit_code == 0);
  CHECK(model.baseline_violations.empty());
  CHECK(model.candidate_violations.empty());

  const auto* acct_a = find_acct(model.baseline_accounting, "A");
  REQUIRE(acct_a != nullptr);
  CHECK(acct_a->q_accepted == 10);
  CHECK(acct_a->q_filled == 4);
  CHECK(acct_a->q_cancelled == 6);
  CHECK(acct_a->raw_open_qty == 6);
  CHECK(acct_a->reported_active_qty == 0);
  CHECK(acct_a->independent_active_qty == 0);
  CHECK(acct_a->conservation_status == ConservationStatus::Satisfied);
  CHECK(acct_a->cancel_completeness_ok);
  CHECK_FALSE(acct_a->mapping_discrepancy_note.empty());

  // Subsequent S2 sell 6 must rest with 0 fills (active = 6).
  const auto* acct_s2 = find_acct(model.baseline_accounting, "S2");
  REQUIRE(acct_s2 != nullptr);
  CHECK(acct_s2->q_filled == 0);
  CHECK(acct_s2->reported_active_qty == 6);
  CHECK(acct_s2->independent_active_qty == 6);
  CHECK(acct_s2->conservation_status == ConservationStatus::Satisfied);
}

TEST_CASE("CE-05: ValidZeroOutput vs Truncated (12) vs Composite InputMismatch+IncompleteEvidence (13)",
          "[counterexamples]") {
  TempDir tmp;
  std::string err;

  // 1. Clean ValidZeroOutput (exit 0)
  {
    CaseManifest m2a;
    REQUIRE(load_case_manifest(case_path("four_orders_repeat_trunc/case_2a.json"), m2a, err));
    const ReportModel r = evaluate_in_process(m2a, tmp);
    CHECK(r.exit_code == 0);
    CHECK(r.aligned_slots.at(0).valid_zero_output);
    CHECK(r.aligned_slots.at(1).valid_zero_output);
  }

  // 2. Truncated evidence only (exit 12, Indeterminate)
  {
    CaseManifest m2b;
    REQUIRE(load_case_manifest(case_path("four_orders_repeat_trunc/case_2b_trunc.json"), m2b, err));
    const ReportModel r = evaluate_in_process(m2b, tmp);
    CHECK(r.exit_code == 12);
    CHECK(r.attribution_status == AttributionStatus::InsufficientEvidence);
    for (const auto& a : r.candidate_accounting) {
      CHECK(a.conservation_status == ConservationStatus::Indeterminate);
    }
  }

  // 3. Composite: pos=1 FileOrder vs LogTimeOrder AND pos=3 abort-before-endmarker -> exit 13
  {
    SideConfig b_cfg;
    b_cfg.engine_id = "liquibook_v2";
    b_cfg.read_order = ReadOrder::FileOrder;

    SideConfig c_cfg;
    c_cfg.engine_id = "liquibook_v2";
    c_cfg.read_order = ReadOrder::LogTimeOrder;
    c_cfg.fault_profile = "abort-before-endmarker-at-pos-3";

    const auto orders_src = case_path("four_orders_repeat_trunc/orders_4.mcap");
    const auto orders_copy = tmp.child("orders_4.mcap");
    std::filesystem::copy_file(orders_src, orders_copy);
    const CaseManifest composite_manifest =
        make_temp_rd_manifest(tmp.path(), "ce05_composite", orders_copy, b_cfg, c_cfg);

    const ReportModel r = evaluate_in_process(composite_manifest, tmp);
    CHECK(r.prefix_input_status == PrefixInputStatus::PrefixInputMismatch);
    CHECK(r.evidence_completeness == EvidenceCompleteness::IncompleteEvidence);
    CHECK(r.comparability_verdict == ComparabilityVerdict::InputMismatchAndIncompleteEvidence);
    CHECK(r.attribution_status == AttributionStatus::InputMismatchAndInsufficientEvidence);
    CHECK(r.exit_code == 13);
    REQUIRE(r.first_input_diff.has_value());
    CHECK(r.first_input_diff->input_pos == 1);
    CHECK(r.first_input_diff->baseline_cmd.order_id == "A");
    CHECK(r.first_input_diff->candidate_cmd.order_id == "B");
    REQUIRE(r.unknown_intervals.size() == 1);
    CHECK(r.unknown_intervals[0].side == "Candidate");
    CHECK(r.unknown_intervals[0].start_pos == 3);
    CHECK(r.unknown_intervals[0].end_pos == 4);
  }
}

TEST_CASE("CE-06: Same final book with process divergence respects TotalsOnly vs FullQueueOrder",
          "[counterexamples]") {
  TempDir tmp;
  CaseManifest manifest;
  std::string err;
  REQUIRE(load_case_manifest(case_path("four_orders_buyer_swap/case.json"), manifest, err));

  // TotalsOnly mode: queue_order_comparison_status must be UnknownTotalsOnly, yet process diff + FIFO violation caught.
  manifest.baseline_spec.sample_full_queue = false;
  manifest.candidate_spec.sample_full_queue = false;
  {
    const ReportModel r = evaluate_in_process(manifest, tmp);
    CHECK(r.queue_order_comparison_status == QueueOrderComparisonStatus::UnknownTotalsOnly);
    CHECK(r.attribution_status == AttributionStatus::ComparableDivergence);
    CHECK(r.exit_code == 10);
    REQUIRE(r.first_observable_diff.has_value());
    CHECK(r.first_observable_diff->input_pos == 3);
    CHECK(r.first_observable_diff->field_name == "counterparty_order_id");
    REQUIRE(r.candidate_violations.size() == 1);
    CHECK(r.candidate_violations[0].kind == InvariantViolationKind::FifoPriorityViolation);
  }

  // FullQueueOrder mode: both end empty -> queue_order_comparison_status == Matched, process diff still caught.
  manifest.baseline_spec.sample_full_queue = true;
  manifest.candidate_spec.sample_full_queue = true;
  {
    const ReportModel r = evaluate_in_process(manifest, tmp);
    CHECK(r.queue_order_comparison_status == QueueOrderComparisonStatus::Matched);
    CHECK(r.attribution_status == AttributionStatus::ComparableDivergence);
    CHECK(r.exit_code == 10);
    REQUIRE(r.first_observable_diff.has_value());
    CHECK(r.first_observable_diff->input_pos == 3);
    REQUIRE(r.candidate_violations.size() == 1);
    CHECK(r.candidate_violations[0].kind == InvariantViolationKind::FifoPriorityViolation);
  }
}

TEST_CASE("CE-07: Dual-wrong trust-raw-open-qty-after-cancel produces empty event diff and exit 14",
          "[counterexamples]") {
  TempDir tmp;
  CaseManifest manifest;
  std::string err;
  REQUIRE(load_case_manifest(case_path("partial_cancel_both_wrong/case.json"), manifest, err));

  const ReportModel model = evaluate_in_process(manifest, tmp);
  CHECK_FALSE(model.first_input_diff.has_value());
  CHECK_FALSE(model.first_observable_diff.has_value());
  CHECK(model.attribution_status == AttributionStatus::BothBuildsViolatedInvariant);
  CHECK(model.exit_code == 14);
  REQUIRE(model.baseline_violations.size() == 1);
  REQUIRE(model.candidate_violations.size() == 1);
  CHECK(model.baseline_violations[0].kind == InvariantViolationKind::ConservationViolation);
  CHECK(model.candidate_violations[0].kind == InvariantViolationKind::ConservationViolation);
  CHECK(model.baseline_violations[0].order_id == "A");
  CHECK(model.candidate_violations[0].order_id == "A");
}

TEST_CASE("Parity regression: liquibook_v2 vs reference_book match on out-of-biz_seq-order streams",
          "[counterexamples]") {
  // 1. cross.mcap under LogTimeOrder (B#2 arrives at pos=1 before A#1 at pos=2)
  {
    TempDir tmp;
    CaseManifest manifest;
    std::string err;
    REQUIRE(load_case_manifest(case_path("four_orders_reordered/case.json"), manifest, err));
    manifest.baseline_spec.engine_id = "liquibook_v2";
    manifest.baseline_spec.read_order = ReadOrder::LogTimeOrder;
    manifest.baseline_spec.fault_profile = "none";
    manifest.candidate_spec.engine_id = "reference_book";
    manifest.candidate_spec.read_order = ReadOrder::LogTimeOrder;
    manifest.candidate_spec.fault_profile = "none";

    const ReportModel model = evaluate_in_process(manifest, tmp);
    CHECK(model.comparability_verdict == ComparabilityVerdict::Comparable);
    CHECK(model.attribution_status == AttributionStatus::ComparableMatch);
    CHECK(model.exit_code == 0);
    CHECK(model.queue_order_comparison_status == QueueOrderComparisonStatus::Matched);
    CHECK_FALSE(model.first_input_diff.has_value());
    CHECK_FALSE(model.first_observable_diff.has_value());
    CHECK(model.baseline_violations.empty());
    CHECK(model.candidate_violations.empty());
  }

  // 2. CE-02 tie_orders.mcap under FileOrder (B#2@100 arrives before A#1@100)
  {
    TempDir tmp;
    const auto mcap_path = tmp.child("tie_orders.mcap");
    std::string err;
    McapFixtureOptions opts;
    opts.channel_topic = "rd/orders";
    opts.message_encoding = "application/json";
    REQUIRE(McapFixtureWriter::WriteRdOrderMessages(
        mcap_path,
        opts,
        {
            {2, 100, 2, CommandType::NewLimit, "B", OrderSide::Buy, 100, 10},
            {1, 100, 1, CommandType::NewLimit, "A", OrderSide::Buy, 100, 10},
            {3, 200, 3, CommandType::NewLimit, "S1", OrderSide::Sell, 100, 10},
        },
        err));

    SideConfig b_cfg;
    b_cfg.engine_id = "liquibook_v2";
    b_cfg.read_order = ReadOrder::FileOrder;
    b_cfg.fault_profile = "none";

    SideConfig c_cfg = b_cfg;
    c_cfg.engine_id = "reference_book";

    const CaseManifest manifest =
        make_temp_rd_manifest(tmp.path(), "parity_tie_fileorder", mcap_path, b_cfg, c_cfg);
    const ReportModel model = evaluate_in_process(manifest, tmp);
    CHECK(model.comparability_verdict == ComparabilityVerdict::Comparable);
    CHECK(model.attribution_status == AttributionStatus::ComparableMatch);
    CHECK(model.exit_code == 0);
    CHECK(model.queue_order_comparison_status == QueueOrderComparisonStatus::Matched);
    CHECK_FALSE(model.first_input_diff.has_value());
    CHECK_FALSE(model.first_observable_diff.has_value());
    CHECK(model.baseline_violations.empty());
    CHECK(model.candidate_violations.empty());
  }
}
