#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include "replaydelta/adapters/orderbook/orderbook_invariants.hpp"
#include "replaydelta/adapters/orderbook/reference_adapter.hpp"
#include "replaydelta/core/analysis/case_reducer.hpp"
#include "replaydelta/core/pipeline/verdict_engine.hpp"

#include <map>
#include <string>
#include <vector>

using namespace replaydelta::core;
using namespace replaydelta::core::analysis;
using namespace replaydelta::adapters::orderbook;
using namespace replaydelta::tests;

namespace {

OrderCommand mk_cmd(uint64_t seq, std::string id, OrderSide side, int64_t px, int64_t qty) {
  OrderCommand c;
  c.input_pos = seq;
  c.biz_seq = seq;
  c.order_id = std::move(id);
  c.cmd_type = CommandType::NewLimit;
  c.side = side;
  c.price_ticks = px;
  c.qty_lots = qty;
  c.raw_log_ns = seq * 100;
  c.raw_mcap_seq = static_cast<uint32_t>(seq);
  c.raw_locator = "prorata#seq=" + std::to_string(seq);
  return c;
}

ExecutionRecord exec_mem(const SideConfig& cfg, RunSide side, const std::vector<OrderCommand>& cmds) {
  ExecutionRecord rec;
  rec.schema_version = std::string(kExecSchemaVersion);
  rec.case_id = "pro_rata_unit";
  rec.input_sha256 = std::string(64, 'd');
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
  }
  StateSample eor = adapter.CaptureStateSample(SamplePoint::EndOfRun, last_pos, VisibilityScope::FullQueueOrder);
  rec.order_reported_active_qty = eor.reported_active_qty_by_order;
  rec.order_raw_open_qty = eor.raw_open_qty_by_order;
  rec.state_samples.push_back(std::move(eor));
  return rec;
}

} // namespace

TEST_CASE("Phase 2C: hand-calculated FIFO vs Pro-Rata (A6, B2, S1=4, S2=4) and external feedback boundary",
          "[phase2c]") {
  TempDir tmp("rd_p2c_fifo_vs_pr_");
  const auto out_dir = tmp.child("out");
  const auto case_file = case_path("pro_rata_exploration/case_fifo_vs_prorata.json");

  const CliRunResult res = run_cli({"pipeline", "--case", case_file.string(), "--out-dir", out_dir.string()});
  INFO("stdout: " << res.stdout_text);
  INFO("stderr: " << res.stderr_text);
  REQUIRE(res.exit_code == 10); // ComparableDivergence

  const auto j = read_json_file(out_dir / "report.json");
  const std::string md = read_text_file(out_dir / "report.md");

  REQUIRE(j["verdict"]["comparability_verdict"] == "Comparable");
  REQUIRE(j["verdict"]["attribution_status"] == "ComparableDivergence");
  REQUIRE(j["verdict"]["queue_order_comparison_status"] == "Matched"); // Both empty after S2!
  REQUIRE(j["baseline_violations"].empty());
  REQUIRE(j["candidate_violations"].empty());

  // External feedback isolation boundary MUST be present in both JSON and Markdown.
  const std::string note = j["verdict"]["exploration_boundary_note"].get<std::string>();
  REQUIRE_FALSE(note.empty());
  REQUIRE(note.find("反馈") != std::string::npos);
  REQUIRE(md.find("外部反馈隔离与适用边界声明") != std::string::npos);

  // Verify exact S1 & S2 allocations: FIFO (4,0)+(2,2)=(6,2), Pro-Rata (3,1)+(3,1)=(6,2).
  REQUIRE(j["aligned_slots"].size() == 4);
  const auto& s1_slot = j["aligned_slots"][2];
  REQUIRE(s1_slot["baseline_events"].size() == 1);
  REQUIRE(s1_slot["baseline_events"][0]["counterparty_order_id"] == "A");
  REQUIRE(s1_slot["baseline_events"][0]["qty_lots"] == 4);

  REQUIRE(s1_slot["candidate_events"].size() == 2);
  REQUIRE(s1_slot["candidate_events"][0]["counterparty_order_id"] == "A");
  REQUIRE(s1_slot["candidate_events"][0]["qty_lots"] == 3);
  REQUIRE(s1_slot["candidate_events"][1]["counterparty_order_id"] == "B");
  REQUIRE(s1_slot["candidate_events"][1]["qty_lots"] == 1);

  const auto& s2_slot = j["aligned_slots"][3];
  REQUIRE(s2_slot["candidate_events"].size() == 2);
  REQUIRE(s2_slot["candidate_events"][0]["counterparty_order_id"] == "A");
  REQUIRE(s2_slot["candidate_events"][0]["qty_lots"] == 3);
  REQUIRE(s2_slot["candidate_events"][1]["counterparty_order_id"] == "B");
  REQUIRE(s2_slot["candidate_events"][1]["qty_lots"] == 1);
}

TEST_CASE("Phase 2C: equal-split (2,2) masking counterexample intercepted by independent Pro-Rata verifier",
          "[phase2c]") {
  TempDir tmp("rd_p2c_eqsplit_");
  const auto out_dir = tmp.child("out");
  const auto case_file = case_path("pro_rata_exploration/case_prorata_equal_split_bug.json");

  const CliRunResult res = run_cli({"pipeline", "--case", case_file.string(), "--out-dir", out_dir.string()});
  INFO("stdout: " << res.stdout_text);
  INFO("stderr: " << res.stderr_text);
  REQUIRE(res.exit_code == 10);

  const auto j = read_json_file(out_dir / "report.json");
  // Even though B filled early on S1 (2 lots) AND cumulative fills (6,2) conserved,
  // independent Pro-Rata verification MUST flag ProRataFormulaViolation on Candidate!
  REQUIRE(j["baseline_violations"].empty());
  REQUIRE_FALSE(j["candidate_violations"].empty());
  REQUIRE(j["candidate_violations"][0]["kind"] == "ProRataFormulaViolation");
  const std::string msg = j["candidate_violations"][0]["message"].get<std::string>();
  REQUIRE(msg.find("expected={A:3, B:1}") != std::string::npos);
  REQUIRE(msg.find("actual={A:2, B:2}") != std::string::npos);

  // Conservation on Candidate still passed (6+2=8), proving conservation alone would miss (2,2)!
  for (const auto& acc : j["candidate_accounting"]) {
    REQUIRE(acc["conservation_status"] == "Satisfied");
  }
}

TEST_CASE("Phase 2C: indivisible allocation requires explicit pro_rata_rounding_policy (no silent default)",
          "[phase2c]") {
  TempDir tmp("rd_p2c_rounding_");

  // 1. Missing rounding policy on A:5, B:2, S1:4 -> MUST fail with exit code 2 (RoundingPolicyRequired).
  {
    const auto out_dir = tmp.child("missing");
    const auto case_file = case_path("pro_rata_exploration/case_prorata_rounding_missing.json");
    const CliRunResult res = run_cli({"pipeline", "--case", case_file.string(), "--out-dir", out_dir.string()});
    REQUIRE(res.exit_code == 2);
  }

  // 2. Explicit floor_plus_fifo_remainder on A:5, B:2, S1:4 -> A:3, B:1, zero violations!
  {
    const auto out_dir = tmp.child("explicit");
    const auto case_file = case_path("pro_rata_exploration/case_prorata_rounding_explicit.json");
    const CliRunResult res = run_cli({"pipeline", "--case", case_file.string(), "--out-dir", out_dir.string()});
    INFO("stdout: " << res.stdout_text);
    INFO("stderr: " << res.stderr_text);
    REQUIRE(res.exit_code == 10);
    const auto j = read_json_file(out_dir / "report.json");
    REQUIRE(j["baseline_violations"].empty());
    REQUIRE(j["candidate_violations"].empty());
    const auto& s1_c = j["aligned_slots"][2]["candidate_events"];
    REQUIRE(s1_c.size() == 2);
    REQUIRE(s1_c[0]["counterparty_order_id"] == "A");
    REQUIRE(s1_c[0]["qty_lots"] == 3);
    REQUIRE(s1_c[1]["counterparty_order_id"] == "B");
    REQUIRE(s1_c[1]["qty_lots"] == 1);
  }

  // 3. Contrast floor_plus_fifo_remainder vs largest_remainder_fifo_tie on A:2, B:5, S1:4:
  //    exact quotients: A=8/7=1 r1, B=20/7=2 r6, leftover=1
  //    - floor_plus_fifo_remainder -> A:2, B:2
  //    - largest_remainder_fifo_tie -> A:1, B:3
  {
    std::vector<OrderCommand> cmds{
        mk_cmd(1, "A", OrderSide::Buy, 100, 2),
        mk_cmd(2, "B", OrderSide::Buy, 100, 5),
        mk_cmd(3, "S1", OrderSide::Sell, 100, 4)};
    SideConfig floor_cfg;
    floor_cfg.engine_id = "reference_book";
    floor_cfg.rule_version = "pro_rata_by_resting_v1";
    floor_cfg.pro_rata_rounding_policy = "floor_plus_fifo_remainder";
    SideConfig largest_cfg = floor_cfg;
    largest_cfg.pro_rata_rounding_policy = "largest_remainder_fifo_tie";

    const ExecutionRecord r_floor = exec_mem(floor_cfg, RunSide::Baseline, cmds);
    const ExecutionRecord r_largest = exec_mem(largest_cfg, RunSide::Candidate, cmds);
    OrderBookInvariantsEvaluator ev;
    REQUIRE(ev.Evaluate(r_floor, {}).violations.empty());
    REQUIRE(ev.Evaluate(r_largest, {}).violations.empty());
    REQUIRE(r_floor.events[0].qty_lots == 2); // A:2
    REQUIRE(r_floor.events[1].qty_lots == 2); // B:2
    REQUIRE(r_largest.events[0].qty_lots == 1); // A:1
    REQUIRE(r_largest.events[1].qty_lots == 3); // B:3
  }
}

TEST_CASE("Phase 2C + 2B synergy: reducing FIFO vs Pro-Rata yields [A,B,S1] or [A,B,S1,S2] and forbids deleting A",
          "[phase2c]") {
  std::vector<OrderCommand> cmds{
      mk_cmd(1, "NOISE_B", OrderSide::Buy, 200, 5),
      mk_cmd(2, "NOISE_S", OrderSide::Sell, 200, 5),
      mk_cmd(3, "A", OrderSide::Buy, 100, 6),
      mk_cmd(4, "B", OrderSide::Buy, 100, 2),
      mk_cmd(5, "S1", OrderSide::Sell, 100, 4),
      mk_cmd(6, "S2", OrderSide::Sell, 100, 4)};

  SideConfig fifo_cfg;
  fifo_cfg.engine_id = "reference_book";
  fifo_cfg.rule_version = "price_time_fifo_v1";
  fifo_cfg.read_order = ReadOrder::BizSeqOrder;

  SideConfig pr_cfg = fifo_cfg;
  pr_cfg.rule_version = "pro_rata_by_resting_v1";

  CaseManifest manifest;
  manifest.schema_version = std::string(kCaseSchemaVersion);
  manifest.case_id = "pro_rata_reduce_synergy";
  manifest.input_sha256 = std::string(64, 'e');
  manifest.baseline_spec = fifo_cfg;
  manifest.candidate_spec = pr_cfg;
  manifest.declared_varied_keys = {"rule_version"};

  OrderBookInvariantsEvaluator evaluator;
  VerdictEngine engine;
  ReductionEvalFn eval_fn = [&](const std::vector<OrderCommand>& sub) -> std::optional<ReportModel> {
    ExecutionRecord br = exec_mem(fifo_cfg, RunSide::Baseline, sub);
    ExecutionRecord cr = exec_mem(pr_cfg, RunSide::Candidate, sub);
    br.case_id = manifest.case_id;
    br.input_sha256 = manifest.input_sha256;
    cr.case_id = manifest.case_id;
    cr.input_sha256 = manifest.input_sha256;
    return engine.Evaluate(manifest, br, cr, evaluator);
  };

  ExecutionRecord base_rec = exec_mem(fifo_cfg, RunSide::Baseline, cmds);
  base_rec.case_id = manifest.case_id;
  base_rec.input_sha256 = manifest.input_sha256;
  const auto orig_rep = eval_fn(cmds);
  REQUIRE(orig_rep.has_value());

  // 1. Without convergence lock -> exact shortest distinguishing prefix [A, B, S1] (deleting A rejected!).
  const auto sig_early = FailureSignature::ExtractFromReport(*orig_rep, false);
  REQUIRE(sig_early.has_value());
  const auto out_early = PreservingReducer::Reduce(cmds, base_rec, *sig_early, eval_fn);
  REQUIRE(out_early.preserved_signature);
  REQUIRE(out_early.final_command_count == 3);
  REQUIRE(out_early.reduced_commands[0].order_id == "A");
  REQUIRE(out_early.reduced_commands[1].order_id == "B");
  REQUIRE(out_early.reduced_commands[2].order_id == "S1");

  // 2. With convergence lock -> retains [A, B, S1, S2] (deleting S2 rejected!).
  const auto sig_conv = FailureSignature::ExtractFromReport(*orig_rep, true);
  REQUIRE(sig_conv.has_value());
  const auto out_conv = PreservingReducer::Reduce(cmds, base_rec, *sig_conv, eval_fn);
  REQUIRE(out_conv.preserved_signature);
  REQUIRE(out_conv.final_command_count == 4);
  REQUIRE(out_conv.reduced_commands[0].order_id == "A");
  REQUIRE(out_conv.reduced_commands[1].order_id == "B");
  REQUIRE(out_conv.reduced_commands[2].order_id == "S1");
  REQUIRE(out_conv.reduced_commands[3].order_id == "S2");
}
