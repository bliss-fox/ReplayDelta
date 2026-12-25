#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include "replaydelta/adapters/orderbook/orderbook_invariants.hpp"
#include "replaydelta/adapters/orderbook/reference_adapter.hpp"
#include "replaydelta/core/analysis/case_reducer.hpp"
#include "replaydelta/core/analysis/chunk_digest.hpp"
#include "replaydelta/core/pipeline/verdict_engine.hpp"

#include <algorithm>
#include <string>
#include <vector>

using namespace replaydelta::core;
using namespace replaydelta::core::analysis;
using namespace replaydelta::adapters::orderbook;
using namespace replaydelta::tests;

namespace {

ExecutionRecord run_cmds_direct(const SideConfig& cfg,
                                RunSide side,
                                const std::vector<OrderCommand>& cmds,
                                bool capture_per_cmd_samples = false) {
  ExecutionRecord rec;
  rec.schema_version = std::string(kExecSchemaVersion);
  rec.case_id = "phase2b_synth";
  rec.input_sha256 = std::string(64, 'b');
  rec.build_info = make_test_build_info(cfg.engine_id);
  rec.effective_config = cfg;
  rec.mcap_read_ok = true;
  rec.has_clean_eof_summary = true;
  rec.repeatability_status = RepeatabilityStatus::Passed;

  ReferenceBookAdapter adapter(cfg.fault_profile, cfg.rule_version, cfg.pro_rata_rounding_policy);
  uint64_t last_pos = 0;
  for (size_t i = 0; i < cmds.size(); ++i) {
    OrderCommand c = cmds[i];
    c.input_pos = static_cast<uint64_t>(i + 1);
    last_pos = c.input_pos;
    rec.actual_consumed_sequence.push_back(c);

    OrderBookStepResult step = adapter.ApplyCommand(c, side);
    for (auto& ev : step.events) {
      ev.run_side = side;
      ev.input_pos = c.input_pos;
      ev.raw_locator = "mem#pos=" + std::to_string(c.input_pos) + ",ord=" + std::to_string(ev.output_ordinal);
      rec.events.push_back(std::move(ev));
    }

    CommandEndMarker m;
    m.input_pos = c.input_pos;
    m.biz_seq = c.biz_seq;
    m.end_status = step.end_status;
    m.emitted_event_count = static_cast<uint32_t>(step.events.size());
    m.source_read_status = "ok";
    rec.end_markers.push_back(std::move(m));

    if (capture_per_cmd_samples) {
      rec.state_samples.push_back(
          adapter.CaptureStateSample(SamplePoint::AfterCommand, c.input_pos, VisibilityScope::FullQueueOrder));
    }
  }

  StateSample eor = adapter.CaptureStateSample(SamplePoint::EndOfRun, last_pos, VisibilityScope::FullQueueOrder);
  rec.order_reported_active_qty = eor.reported_active_qty_by_order;
  rec.order_raw_open_qty = eor.raw_open_qty_by_order;
  rec.state_samples.push_back(std::move(eor));
  return rec;
}

OrderCommand mk_limit(uint64_t seq, std::string id, OrderSide s, int64_t px, int64_t qty) {
  OrderCommand c;
  c.input_pos = seq;
  c.biz_seq = seq;
  c.order_id = std::move(id);
  c.cmd_type = CommandType::NewLimit;
  c.side = s;
  c.price_ticks = px;
  c.qty_lots = qty;
  c.raw_log_ns = seq * 100;
  c.raw_mcap_seq = static_cast<uint32_t>(seq);
  c.raw_locator = "synth#seq=" + std::to_string(seq);
  return c;
}

OrderCommand mk_cancel(uint64_t seq, std::string id) {
  OrderCommand c;
  c.input_pos = seq;
  c.biz_seq = seq;
  c.order_id = std::move(id);
  c.cmd_type = CommandType::Cancel;
  c.side = OrderSide::None;
  c.price_ticks = 0;
  c.qty_lots = 0;
  c.raw_log_ns = seq * 100;
  c.raw_mcap_seq = static_cast<uint32_t>(seq);
  c.raw_locator = "synth#seq=" + std::to_string(seq);
  return c;
}

} // namespace

TEST_CASE("Phase 2B: ChunkDigester + BlockDiffLocator catches diverge-then-converge that point-state binary search misses",
          "[phase2b]") {
  // Build a 40-command trace:
  // pos 1..8: identical unrelated trades at price 200 (2 full chunks of size 4).
  // pos 9..12: A(buy 100x10), B(buy 100x10), S1(sell 100x10), S2(sell 100x10) -> diverges at S1(pos 11), reconverges at S2(pos 12)!
  // pos 13..40: identical unrelated trades at price 300.
  std::vector<OrderCommand> cmds;
  uint64_t seq = 1;
  for (int i = 0; i < 4; ++i) {
    cmds.push_back(mk_limit(seq, "PRE_B" + std::to_string(i), OrderSide::Buy, 200, 5));
    ++seq;
    cmds.push_back(mk_limit(seq, "PRE_S" + std::to_string(i), OrderSide::Sell, 200, 5));
    ++seq;
  }
  cmds.push_back(mk_limit(seq++, "A", OrderSide::Buy, 100, 10));  // pos 9
  cmds.push_back(mk_limit(seq++, "B", OrderSide::Buy, 100, 10));  // pos 10
  cmds.push_back(mk_limit(seq++, "S1", OrderSide::Sell, 100, 10)); // pos 11 (FIRST DIVERGENCE!)
  cmds.push_back(mk_limit(seq++, "S2", OrderSide::Sell, 100, 10)); // pos 12 (RECONVERGES TO EMPTY!)
  for (int i = 0; i < 14; ++i) {
    cmds.push_back(mk_limit(seq, "POST_B" + std::to_string(i), OrderSide::Buy, 300, 5));
    ++seq;
    cmds.push_back(mk_limit(seq, "POST_S" + std::to_string(i), OrderSide::Sell, 300, 5));
    ++seq;
  }
  REQUIRE(cmds.size() == 40);

  SideConfig base_cfg;
  base_cfg.engine_id = "reference_book";
  base_cfg.read_order = ReadOrder::BizSeqOrder;
  SideConfig cand_cfg = base_cfg;
  cand_cfg.fault_profile = "swap-first-two-buyers";

  const ExecutionRecord b_rec = run_cmds_direct(base_cfg, RunSide::Baseline, cmds, true);
  const ExecutionRecord c_rec = run_cmds_direct(cand_cfg, RunSide::Candidate, cmds, true);

  // Counterexample proof: naive point-state binary search checks mid=20 -> states are identical ->
  // assumes [1..20] is clean and searches [21..40] -> COMPLETELY MISSES pos=11!
  auto point_states_equal = [&](size_t idx_0based) {
    return b_rec.state_samples[idx_0based].bid_queue_levels == c_rec.state_samples[idx_0based].bid_queue_levels &&
           b_rec.state_samples[idx_0based].ask_queue_levels == c_rec.state_samples[idx_0based].ask_queue_levels;
  };
  REQUIRE(point_states_equal(19)); // pos=20 midpoint is equal -> binary search goes right!
  REQUIRE(point_states_equal(39)); // final pos=40 is equal -> binary search reports NO DIFF!
  REQUIRE_FALSE(point_states_equal(10)); // pos=11 actually diverged!

  // Ordered ChunkDigester + BlockDiffLocator (chunk_size=4) skips 2 identical prefix chunks,
  // stops on chunk #2 ([9..12]), and pinpoints exact pos=11 counterparty_order_id A vs B!
  const ChunkDiffLocation loc = BlockDiffLocator::LocateFirstDivergentChunk(b_rec, c_rec, 4);
  REQUIRE(loc.diverged);
  REQUIRE(loc.total_baseline_chunks == 10);
  REQUIRE(loc.chunks_skipped == 2);
  REQUIRE(loc.first_divergent_chunk_index.has_value());
  REQUIRE(*loc.first_divergent_chunk_index == 2);
  REQUIRE(loc.chunk_start_pos == 9);
  REQUIRE(loc.chunk_end_pos == 12);
  REQUIRE(loc.first_diff_input_pos.has_value());
  REQUIRE(*loc.first_diff_input_pos == 11);
  REQUIRE(loc.first_diff_output_ordinal.has_value());
  REQUIRE(*loc.first_diff_output_ordinal == 0);
  REQUIRE(loc.field_name == "counterparty_order_id");
  REQUIRE(loc.baseline_value == "A");
  REQUIRE(loc.candidate_value == "B");
}

TEST_CASE("Phase 2B: DependencyDagBuilder strict partial order and refined cross-checkpoint active subset",
          "[phase2b]") {
  // Orders 1-2 trade and complete BEFORE checkpoint at pos 4; order 3 remains active AT checkpoint.
  // Checkpoint refined subset MUST link order 3 (active) to checkpoint/restore, NOT dead orders 1-2!
  std::vector<OrderCommand> cmds{
      mk_limit(1, "DEAD_B", OrderSide::Buy, 200, 5),   // idx 0 (fully filled at idx 1)
      mk_limit(2, "DEAD_S", OrderSide::Sell, 200, 5),  // idx 1
      mk_limit(3, "LIVE_A", OrderSide::Buy, 100, 10),  // idx 2 (active at checkpoint pos=4)
      mk_limit(4, "LIVE_B", OrderSide::Buy, 100, 10),  // idx 3 (checkpoint pos=4)
      mk_limit(5, "LIVE_S1", OrderSide::Sell, 100, 10) // idx 4 (restore pos=5)
  };
  SideConfig cfg;
  cfg.engine_id = "reference_book";
  cfg.read_order = ReadOrder::BizSeqOrder;
  const ExecutionRecord rec = run_cmds_direct(cfg, RunSide::Baseline, cmds);

  const DependencyDag dag = DependencyDagBuilder::Build(rec, {4}, {5});
  REQUIRE(dag.IsStrictlyAcyclic());

  auto has_edge = [&](size_t from, size_t to, const std::string& kind) {
    for (const auto& e : dag.edges) {
      if (e.from_index == from && e.to_index == to && e.kind == kind) {
        return true;
      }
    }
    return false;
  };

  REQUIRE(has_edge(0, 1, "maker_to_taker"));
  REQUIRE(has_edge(2, 3, "checkpoint_active_subset")); // LIVE_A active at cp pos=4 -> linked!
  REQUIRE(has_edge(2, 4, "checkpoint_active_subset")); // LIVE_A linked to restore pos=5!
  REQUIRE_FALSE(has_edge(0, 3, "checkpoint_active_subset")); // DEAD_B already filled -> NOT locked!
  REQUIRE_FALSE(has_edge(1, 3, "checkpoint_active_subset")); // DEAD_S already filled -> NOT locked!
}

TEST_CASE("Phase 2B: PreservingReducer vs fair-budget ddmin, anti-drift, convergence lock, and regression triad",
          "[phase2b]") {
  // Build a 20-command noisy trace containing cancel pairs + unrelated fills + target [A, B, S1, S2].
  std::vector<OrderCommand> cmds;
  uint64_t seq = 1;
  cmds.push_back(mk_limit(seq++, "N_C1", OrderSide::Buy, 50, 5));
  cmds.push_back(mk_cancel(seq++, "N_C1"));
  for (int i = 0; i < 4; ++i) {
    cmds.push_back(mk_limit(seq++, "NOISE_B" + std::to_string(i), OrderSide::Buy, 200 + i, 3));
    cmds.push_back(mk_limit(seq++, "NOISE_S" + std::to_string(i), OrderSide::Sell, 200 + i, 3));
  }
  cmds.push_back(mk_limit(seq++, "A", OrderSide::Buy, 100, 10));
  cmds.push_back(mk_limit(seq++, "B", OrderSide::Buy, 100, 10));
  cmds.push_back(mk_limit(seq++, "S1", OrderSide::Sell, 100, 10));
  cmds.push_back(mk_limit(seq++, "S2", OrderSide::Sell, 100, 10));
  for (int i = 0; i < 3; ++i) {
    cmds.push_back(mk_limit(seq++, "TAIL_B" + std::to_string(i), OrderSide::Buy, 300 + i, 2));
    cmds.push_back(mk_limit(seq++, "TAIL_S" + std::to_string(i), OrderSide::Sell, 300 + i, 2));
  }
  REQUIRE(cmds.size() == 20);

  SideConfig base_cfg;
  base_cfg.engine_id = "reference_book";
  base_cfg.read_order = ReadOrder::BizSeqOrder;
  SideConfig cand_cfg = base_cfg;
  cand_cfg.fault_profile = "swap-first-two-buyers";

  CaseManifest manifest;
  manifest.schema_version = std::string(kCaseSchemaVersion);
  manifest.case_id = "phase2b_noisy_swap";
  manifest.input_sha256 = std::string(64, 'c');
  manifest.baseline_spec = base_cfg;
  manifest.candidate_spec = cand_cfg;

  OrderBookInvariantsEvaluator evaluator;
  VerdictEngine engine;

  auto eval_pair = [&](const SideConfig& bcfg, const SideConfig& ccfg) -> ReductionEvalFn {
    return [&, bcfg, ccfg](const std::vector<OrderCommand>& sub) -> std::optional<ReportModel> {
      ExecutionRecord br = run_cmds_direct(bcfg, RunSide::Baseline, sub);
      ExecutionRecord cr = run_cmds_direct(ccfg, RunSide::Candidate, sub);
      br.case_id = manifest.case_id;
      br.input_sha256 = manifest.input_sha256;
      cr.case_id = manifest.case_id;
      cr.input_sha256 = manifest.input_sha256;
      return engine.Evaluate(manifest, br, cr, evaluator);
    };
  };

  ExecutionRecord orig_base = run_cmds_direct(base_cfg, RunSide::Baseline, cmds);
  orig_base.case_id = manifest.case_id;
  orig_base.input_sha256 = manifest.input_sha256;
  const auto orig_rep = eval_pair(base_cfg, cand_cfg)(cmds);
  REQUIRE(orig_rep.has_value());

  // 1. Without convergence lock -> reduces to exact minimal 3 commands [A, B, S1], preserving A!
  {
    const auto sig = FailureSignature::ExtractFromReport(*orig_rep, false);
    REQUIRE(sig.has_value());
    REQUIRE(sig->violation_kind == InvariantViolationKind::FifoPriorityViolation);

    // Anti-drift test: a report that turned FIFO failure into OrderRejected MUST be rejected!
    ReportModel drifted = *orig_rep;
    AlignedSlot rej_slot;
    rej_slot.input_pos = 1;
    CommandEndMarker rm;
    rm.input_pos = 1;
    rm.end_status = CommandEndStatus::Rejected;
    rej_slot.candidate_end_marker = rm;
    drifted.aligned_slots.push_back(rej_slot);
    bool was_drifted = false;
    REQUIRE_FALSE(sig->Matches(drifted, &was_drifted));
    REQUIRE(was_drifted);

    const ReductionComparisonReport cmp = CompareReducers(
        cmds, orig_base, *sig, eval_pair(base_cfg, cand_cfg), ReductionBudget{200, 10000});

    REQUIRE(cmp.dag_outcome.preserved_signature);
    REQUIRE(cmp.ddmin_outcome.preserved_signature);
    REQUIRE(cmp.dag_outcome.final_command_count == 3);
    REQUIRE(cmp.ddmin_outcome.final_command_count == 3);
    REQUIRE(cmp.dag_outcome.reduced_commands[0].order_id == "A");
    REQUIRE(cmp.dag_outcome.reduced_commands[1].order_id == "B");
    REQUIRE(cmp.dag_outcome.reduced_commands[2].order_id == "S1");
    // DAG causal leap uses significantly fewer reruns than blind ddmin!
    REQUIRE(cmp.dag_outcome.reruns < cmp.ddmin_outcome.reruns);

    // Regression Triad verification after fixing the candidate bug (fault_profile="none"):
    std::vector<OrderCommand> healthy_ctrl{
        mk_limit(1, "H1", OrderSide::Buy, 100, 5),
        mk_limit(2, "H2", OrderSide::Sell, 100, 5)};
    const TriadVerificationResult triad = VerifyRegressionTriad(
        cmp.dag_outcome.reduced_commands, cmds, healthy_ctrl, eval_pair(base_cfg, base_cfg));
    REQUIRE(triad.all_passed());
  }

  // 2. With require_final_convergence=true -> MUST retain S2 ([A, B, S1, S2])!
  {
    const auto sig_conv = FailureSignature::ExtractFromReport(*orig_rep, true);
    REQUIRE(sig_conv.has_value());
    const ReductionOutcome out_conv = PreservingReducer::Reduce(
        cmds, orig_base, *sig_conv, eval_pair(base_cfg, cand_cfg), ReductionBudget{200, 10000});
    REQUIRE(out_conv.preserved_signature);
    REQUIRE(out_conv.final_command_count == 4);
    REQUIRE(out_conv.reduced_commands[0].order_id == "A");
    REQUIRE(out_conv.reduced_commands[1].order_id == "B");
    REQUIRE(out_conv.reduced_commands[2].order_id == "S1");
    REQUIRE(out_conv.reduced_commands[3].order_id == "S2");
  }
}

TEST_CASE("Phase 2B: CLI chunk-diff and reduce end-to-end", "[phase2b]") {
  TempDir tmp("rd_p2b_cli_");
  const auto pipe_dir = tmp.child("case3_pipe");
  const auto case3_json = case_path("four_orders_buyer_swap/case.json");

  const CliRunResult pipe_res = run_cli(
      {"pipeline", "--case", case3_json.string(), "--out-dir", pipe_dir.string()});
  REQUIRE(pipe_res.exit_code == 10);

  const auto cd_dir = tmp.child("chunk_diff_out");
  const CliRunResult cd_res = run_cli({
      "chunk-diff",
      "--baseline", (pipe_dir / "exec_baseline.jsonl").string(),
      "--candidate", (pipe_dir / "exec_candidate.jsonl").string(),
      "--chunk-size", "2",
      "--out-dir", cd_dir.string()});
  REQUIRE(cd_res.exit_code == 10);
  const auto cd_json = read_json_file(cd_dir / "chunk_diff_report.json");
  REQUIRE(cd_json["diverged"] == true);
  REQUIRE(cd_json["chunks_skipped"] == 1);
  REQUIRE(cd_json["first_diff_input_pos"] == 3);

  const auto red_dir = tmp.child("reduce_out");
  const CliRunResult red_res = run_cli({
      "reduce",
      "--case", case3_json.string(),
      "--out-dir", red_dir.string()});
  REQUIRE(red_res.exit_code == 0);
  const auto red_json = read_json_file(red_dir / "reduction_report.json");
  REQUIRE(red_json["dag_preserving_reducer"]["preserved_signature"] == true);
  REQUIRE(red_json["dag_preserving_reducer"]["final_command_count"] == 3);
  REQUIRE(red_json["ddmin_baseline"]["preserved_signature"] == true);
  REQUIRE(red_json["ddmin_baseline"]["final_command_count"] == 3);
}
