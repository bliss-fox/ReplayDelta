#include "replaydelta/adapters/orderbook/orderbook_runner.hpp"

#include "replaydelta/adapters/orderbook/json_codecs.hpp"
#include "replaydelta/adapters/orderbook/liquibook_adapter.hpp"
#include "replaydelta/adapters/orderbook/mcap_archive_reader.hpp"
#include "replaydelta/adapters/orderbook/mcap_fixture_writer.hpp"
#include "replaydelta/adapters/orderbook/orderbook_invariants.hpp"
#include "replaydelta/adapters/orderbook/reference_adapter.hpp"
#include "replaydelta/adapters/orderbook/runner_orchestrator.hpp"
#include "replaydelta/adapters/orderbook/verdict_engine.hpp"
#include "replaydelta/core/trace/trace_reducer.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <sstream>

#ifndef REPLAYDELTA_GIT_COMMIT
#define REPLAYDELTA_GIT_COMMIT "unknown"
#endif

#ifndef REPLAYDELTA_BUILD_CONFIG
#define REPLAYDELTA_BUILD_CONFIG "unknown"
#endif

namespace replaydelta::adapters::orderbook {

namespace {

BuildMetadata make_build_metadata(const SideConfig& cfg) {
  BuildMetadata meta;
  meta.engine_id = cfg.engine_id;
  meta.rule_version = cfg.rule_version;
  meta.git_commit = REPLAYDELTA_GIT_COMMIT;
  meta.compiler_ver = replaydelta::core::DetectCompilerVersion();
  meta.cpp_std = "C++20";
  meta.build_config = REPLAYDELTA_BUILD_CONFIG;
  return meta;
}

replaydelta::core::Verdict map_attribution_to_verdict(AttributionStatus s) noexcept {
  switch (s) {
    case AttributionStatus::ComparableMatch:
      return replaydelta::core::Verdict::Match;
    case AttributionStatus::ComparableDivergence:
      return replaydelta::core::Verdict::Diff;
    case AttributionStatus::BothBuildsViolatedInvariant:
    case AttributionStatus::SingleBuildViolatedInvariant:
      return replaydelta::core::Verdict::RuleViolation;
    case AttributionStatus::SuspendedInputMismatch:
    case AttributionStatus::InsufficientEvidence:
    case AttributionStatus::InputMismatchAndInsufficientEvidence:
    case AttributionStatus::SuspendedNonDeterministic:
      return replaydelta::core::Verdict::NotComparable;
  }
  return replaydelta::core::Verdict::Error;
}

std::string slot_status_to_report_status(SlotStatus st, bool has_viol) {
  if (st == SlotStatus::InputMismatch) return "input_mismatch";
  if (st == SlotStatus::IncompleteOrUnknown) return "missing_candidate";
  if (has_viol) return "violation";
  if (st == SlotStatus::OutputDiverged) return "diff";
  return "match";
}

ExecutionRecord run_in_memory_commands(const CaseManifest& manifest,
                                       const SideConfig& cfg,
                                       RunSide side,
                                       const std::vector<OrderCommand>& cmds,
                                       std::string& error) {
  ExecutionRecord rec;
  auto adapter = CreateOrderBookAdapter(cfg, error);
  if (!adapter) {
    return rec;
  }
  rec.schema_version = std::string(kExecSchemaVersion);
  rec.case_id = manifest.case_id;
  rec.input_sha256 = manifest.input_sha256;
  rec.build_info = make_build_metadata(cfg);
  rec.effective_config = cfg;
  rec.mcap_read_ok = true;

  std::vector<OrderCommand> ordered = cmds;
  if (cfg.read_order == ReadOrder::LogTimeOrder) {
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const OrderCommand& a, const OrderCommand& b) {
                       return a.raw_log_ns < b.raw_log_ns;
                     });
  } else if (cfg.read_order == ReadOrder::BizSeqOrder) {
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const OrderCommand& a, const OrderCommand& b) {
                       return a.biz_seq < b.biz_seq;
                     });
  }

  uint64_t last_pos = 0;
  for (size_t i = 0; i < ordered.size(); ++i) {
    OrderCommand cmd = ordered[i];
    cmd.input_pos = static_cast<uint64_t>(i + 1);
    last_pos = cmd.input_pos;
    rec.actual_consumed_sequence.push_back(cmd);

    OrderBookStepResult step = adapter->ApplyCommand(cmd, side);
    for (const auto& ev : step.events) {
      rec.events.push_back(ev);
    }

    if (cfg.fault_profile == "abort-before-endmarker-at-pos-3" && cmd.input_pos == 3) {
      return rec;
    }

    CommandEndMarker marker;
    marker.input_pos = cmd.input_pos;
    marker.biz_seq = cmd.biz_seq;
    marker.end_status = step.end_status;
    marker.emitted_event_count = static_cast<uint32_t>(step.events.size());
    marker.source_read_status = "ok";
    rec.end_markers.push_back(std::move(marker));
  }

  const VisibilityScope scope =
      cfg.sample_full_queue ? VisibilityScope::FullQueueOrder : VisibilityScope::TotalsOnly;
  StateSample final_sample = adapter->CaptureStateSample(SamplePoint::EndOfRun, last_pos, scope);
  rec.order_reported_active_qty = final_sample.reported_active_qty_by_order;
  rec.order_raw_open_qty = final_sample.raw_open_qty_by_order;
  rec.state_samples.push_back(std::move(final_sample));
  rec.has_clean_eof_summary = true;
  return rec;
}

} // namespace

std::unique_ptr<IOrderBookAdapter> CreateOrderBookAdapter(const SideConfig& cfg, std::string& error) {
  if (cfg.engine_id == "liquibook_v2") {
    return std::make_unique<LiquibookAdapter>(cfg.fault_profile);
  }
  if (cfg.engine_id == "reference_book") {
    return std::make_unique<ReferenceBookAdapter>(
        cfg.fault_profile, cfg.rule_version, cfg.pro_rata_rounding_policy);
  }
  error = "Unsupported OrderBook engine_id: '" + cfg.engine_id + "'";
  return nullptr;
}

replaydelta::core::DiffReport BridgeOrderBookReport(const ReportModel& ob,
                                                    const std::string& mode) {
  replaydelta::core::DiffReport rep;
  rep.mode = mode;
  rep.case_id = ob.case_id;
  rep.verdict = map_attribution_to_verdict(ob.attribution_status);
  rep.exit_code = replaydelta::core::verdict_exit_code(rep.verdict);

  rep.baseline_label = ob.baseline_meta.effective_config.engine_id + " (" +
                       ob.baseline_meta.effective_config.rule_version + ", " +
                       std::string(to_string(ob.baseline_meta.effective_config.read_order)) + ")";
  rep.candidate_label = ob.candidate_meta.effective_config.engine_id + " (" +
                        ob.candidate_meta.effective_config.rule_version + ", " +
                        std::string(to_string(ob.candidate_meta.effective_config.read_order)) + ")";
  rep.baseline_sha256 = ob.input_sha256;
  rep.candidate_sha256 = ob.input_sha256;
  size_t b_cnt = 0;
  size_t c_cnt = 0;
  for (const auto& s : ob.aligned_slots) {
    if (s.baseline_cmd.has_value()) ++b_cnt;
    if (s.candidate_cmd.has_value()) ++c_cnt;
  }
  rep.baseline_record_count = b_cnt;
  rep.candidate_record_count = c_cnt;
  rep.aligned_record_count = ob.aligned_slots.size();
  rep.baseline_has_end_marker = ob.baseline_meta.has_clean_eof_summary;
  rep.candidate_has_end_marker = ob.candidate_meta.has_clean_eof_summary;

  if (ob.comparability_verdict != ComparabilityVerdict::Comparable) {
    rep.not_comparable_reasons.push_back(std::string(to_string(ob.comparability_verdict)));
  }
  for (const auto& sp : ob.unknown_intervals) {
    rep.not_comparable_reasons.push_back(
        sp.side + " unknown span [" +
        std::to_string(sp.start_pos) + ".." + std::to_string(sp.end_pos) + "]: " +
        std::string(to_string(sp.reason)) + (sp.detail.empty() ? "" : (" (" + sp.detail + ")")));
  }

  // Convert violations from both sides.
  std::map<uint64_t, bool> viol_positions;
  auto push_viol = [&](const std::string& side, const InvariantViolation& iv) {
    viol_positions[iv.input_pos] = true;
    rep.violations.push_back(replaydelta::core::RuleViolation{
        side,
        std::string(to_string(iv.kind)),
        "orderbook_invariant",
        iv.input_pos,
        iv.input_pos,
        iv.order_id.empty() ? ("#" + std::to_string(iv.input_pos)) : iv.order_id,
        iv.order_id,
        iv.message,
        iv.raw_locator,
        std::string(to_string(iv.kind))});
  };
  for (const auto& v : ob.baseline_violations) push_viol("baseline", v);
  for (const auto& v : ob.candidate_violations) push_viol("candidate", v);

  // Under unified rd.report.v2 semantics, any comparable run with invariant violations
  // on either side classifies as RULE_VIOLATION (exit 11) rather than plain DIFF (exit 10).
  if (rep.verdict != replaydelta::core::Verdict::NotComparable && !rep.violations.empty()) {
    rep.verdict = replaydelta::core::Verdict::RuleViolation;
    rep.exit_code = replaydelta::core::verdict_exit_code(rep.verdict);
  }

  if (ob.first_input_diff.has_value()) {
    const auto& id = *ob.first_input_diff;
    rep.first_input_diff = replaydelta::core::FieldDiff{
        id.input_pos, id.input_pos, id.input_pos,
        "#" + std::to_string(id.input_pos),
        "input.command",
        id.baseline_cmd.order_id + "@" + std::to_string(id.baseline_cmd.raw_log_ns),
        id.candidate_cmd.order_id + "@" + std::to_string(id.candidate_cmd.raw_log_ns),
        "", "exact", true};
  }

  if (ob.first_observable_diff.has_value()) {
    const auto& od = *ob.first_observable_diff;
    rep.first_output_diff = replaydelta::core::FieldDiff{
        od.input_pos, od.input_pos, od.input_pos,
        "#" + std::to_string(od.input_pos),
        od.field_name,
        od.baseline_value,
        od.candidate_value,
        "", "exact", false};
  }

  for (const auto& slot : ob.aligned_slots) {
    replaydelta::core::RecordDiffEntry entry;
    entry.record_index = slot.input_pos;
    entry.baseline_line = slot.input_pos;
    entry.candidate_line = slot.input_pos;
    entry.key = slot.baseline_cmd.has_value()
                    ? slot.baseline_cmd->order_id
                    : (slot.candidate_cmd.has_value() ? slot.candidate_cmd->order_id
                                                      : ("#" + std::to_string(slot.input_pos)));
    const bool has_viol = viol_positions.count(slot.input_pos) > 0;
    entry.status = slot_status_to_report_status(slot.slot_status, has_viol);

    nlohmann::json b_events = nlohmann::json::array();
    for (const auto& ev : slot.baseline_events) b_events.push_back(to_json(ev));
    nlohmann::json c_events = nlohmann::json::array();
    for (const auto& ev : slot.candidate_events) c_events.push_back(to_json(ev));

    entry.baseline_json = nlohmann::json{
        {"command", slot.baseline_cmd.has_value() ? to_json(*slot.baseline_cmd) : nlohmann::json(nullptr)},
        {"events", std::move(b_events)}};
    entry.candidate_json = nlohmann::json{
        {"command", slot.candidate_cmd.has_value() ? to_json(*slot.candidate_cmd) : nlohmann::json(nullptr)},
        {"events", std::move(c_events)}};

    if (slot.slot_status == SlotStatus::InputMismatch) {
      entry.field_diffs.push_back(replaydelta::core::FieldDiff{
          slot.input_pos, slot.input_pos, slot.input_pos, entry.key, "input.command",
          slot.baseline_cmd ? slot.baseline_cmd->order_id : "<missing>",
          slot.candidate_cmd ? slot.candidate_cmd->order_id : "<missing>",
          "", "exact", true});
      ++rep.total_diff_records;
      ++rep.total_field_diffs;
    } else if (slot.slot_status == SlotStatus::OutputDiverged) {
      const size_t min_ev = std::min(slot.baseline_events.size(), slot.candidate_events.size());
      size_t added_diffs = 0;
      for (size_t ei = 0; ei < min_ev; ++ei) {
        const auto& be = slot.baseline_events[ei];
        const auto& ce = slot.candidate_events[ei];
        const std::string ep = "events." + std::to_string(ei) + ".";
        auto push_ev_diff = [&](const char* fname, const std::string& bv, const std::string& cv) {
          entry.field_diffs.push_back(replaydelta::core::FieldDiff{
              slot.input_pos, slot.input_pos, slot.input_pos, entry.key, ep + fname,
              bv, cv, "", "exact", false});
          ++added_diffs;
        };
        if (be.event_kind != ce.event_kind) {
          push_ev_diff("event_kind",
                       std::string(to_string(be.event_kind)),
                       std::string(to_string(ce.event_kind)));
        }
        if (be.subject_order_id != ce.subject_order_id) {
          push_ev_diff("subject_order_id", be.subject_order_id, ce.subject_order_id);
        }
        if (be.counterparty_order_id != ce.counterparty_order_id) {
          push_ev_diff("counterparty_order_id", be.counterparty_order_id, ce.counterparty_order_id);
        }
        if (be.price_ticks != ce.price_ticks) {
          push_ev_diff("price_ticks", std::to_string(be.price_ticks), std::to_string(ce.price_ticks));
        }
        if (be.qty_lots != ce.qty_lots) {
          push_ev_diff("qty_lots", std::to_string(be.qty_lots), std::to_string(ce.qty_lots));
        }
        if (be.detail != ce.detail) {
          push_ev_diff("detail", be.detail, ce.detail);
        }
      }
      if (slot.baseline_events.size() != slot.candidate_events.size() || added_diffs == 0) {
        entry.field_diffs.push_back(replaydelta::core::FieldDiff{
            slot.input_pos, slot.input_pos, slot.input_pos, entry.key, "events.count",
            std::to_string(slot.baseline_events.size()),
            std::to_string(slot.candidate_events.size()),
            "", "exact", false});
        ++added_diffs;
      }
      ++rep.total_diff_records;
      rep.total_field_diffs += added_diffs;
    } else if (slot.slot_status == SlotStatus::IncompleteOrUnknown) {
      ++rep.total_diff_records;
    }

    rep.records.push_back(std::move(entry));
  }

  std::ostringstream sum;
  sum << "OrderBook [" << to_string(ob.attribution_status) << "]: "
      << ob.aligned_slots.size() << " slot(s), "
      << rep.total_diff_records << " divergent, "
      << rep.violations.size() << " invariant violation(s)";
  if (!ob.recommended_next_experiment.empty()) {
    sum << " - " << ob.recommended_next_experiment;
  }
  rep.summary = sum.str();

  rep.metadata = nlohmann::json{
      {"orderbook_attribution_status", std::string(to_string(ob.attribution_status))},
      {"comparability_verdict", std::string(to_string(ob.comparability_verdict))},
      {"queue_order_status", std::string(to_string(ob.queue_order_comparison_status))},
      {"baseline_engine", ob.baseline_meta.effective_config.engine_id},
      {"candidate_engine", ob.candidate_meta.effective_config.engine_id},
      {"baseline_rule", ob.baseline_meta.effective_config.rule_version},
      {"candidate_rule", ob.candidate_meta.effective_config.rule_version},
      {"baseline_fault_profile", ob.baseline_meta.effective_config.fault_profile},
      {"candidate_fault_profile", ob.candidate_meta.effective_config.fault_profile},
      {"baseline_accounting_count", ob.baseline_accounting.size()},
      {"candidate_accounting_count", ob.candidate_accounting.size()}};

  return rep;
}

bool CompareOrderBookCase(const std::filesystem::path& case_json_path,
                          replaydelta::core::DiffReport& out_report,
                          std::string& error) {
  CaseManifest manifest;
  if (!load_case_manifest(case_json_path, manifest, error)) {
    return false;
  }

  auto base_adapter = CreateOrderBookAdapter(manifest.baseline_spec, error);
  if (!base_adapter) return false;
  auto cand_adapter = CreateOrderBookAdapter(manifest.candidate_spec, error);
  if (!cand_adapter) return false;

  McapArchiveReader reader;
  RunnerOrchestrator runner;

  const auto tb0 = std::chrono::steady_clock::now();
  RunnerResult base_res = runner.Run(
      manifest, RunSide::Baseline, manifest.baseline_spec,
      make_build_metadata(manifest.baseline_spec), reader, *base_adapter);
  const double base_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tb0).count();
  if (base_res.preflight_failed) {
    error = "Baseline failed: " + base_res.error_message;
    return false;
  }

  const auto tc0 = std::chrono::steady_clock::now();
  RunnerResult cand_res = runner.Run(
      manifest, RunSide::Candidate, manifest.candidate_spec,
      make_build_metadata(manifest.candidate_spec), reader, *cand_adapter);
  const double cand_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tc0).count();
  if (cand_res.preflight_failed) {
    error = "Candidate failed: " + cand_res.error_message;
    return false;
  }

  OrderBookInvariantsEvaluator evaluator;
  VerdictEngine verdict_engine;
  const ReportModel ob_report = verdict_engine.Evaluate(
      manifest, base_res.record, cand_res.record, evaluator);

  out_report = BridgeOrderBookReport(ob_report, "orderbook");
  out_report.baseline_duration_ms = base_ms;
  out_report.candidate_duration_ms = cand_ms;
  return true;
}

bool ReduceOrderBookCase(const std::filesystem::path& case_json_path,
                         const std::filesystem::path& out_dir,
                         replaydelta::core::DiffReport& out_report,
                         std::string& error) {
  CaseManifest manifest;
  if (!load_case_manifest(case_json_path, manifest, error)) {
    return false;
  }

  // Run baseline comparison first to determine target non-MATCH verdict.
  replaydelta::core::DiffReport orig_report;
  if (!CompareOrderBookCase(case_json_path, orig_report, error)) {
    return false;
  }
  if (orig_report.verdict == replaydelta::core::Verdict::Match) {
    error = "Original OrderBook case already matches (nothing to reduce)";
    return false;
  }
  const replaydelta::core::Verdict target_verdict = orig_report.verdict;

  McapArchiveReader reader;
  ArchiveReadResult read_res = reader.ReadCommands(manifest, ReadOrder::FileOrder);
  if (!read_res.mcap_read_ok || read_res.commands.empty()) {
    error = "Unable to read commands from OrderBook archive for reduction: " + read_res.mcap_read_error;
    return false;
  }

  // Wrap commands as TraceRecords so we reuse the exact dependency-aware TraceReducer (dep_key = "order_id").
  std::vector<replaydelta::core::TraceRecord> cmd_records;
  cmd_records.reserve(read_res.commands.size());
  for (size_t i = 0; i < read_res.commands.size(); ++i) {
    replaydelta::core::TraceRecord r;
    r.line_no = static_cast<uint64_t>(i + 1);
    r.data = to_json(read_res.commands[i]);
    r.data["_orig_idx"] = i;
    cmd_records.push_back(std::move(r));
  }

  OrderBookInvariantsEvaluator evaluator;
  VerdictEngine verdict_engine;

  auto predicate = [&](const std::vector<replaydelta::core::TraceRecord>& subset) -> bool {
    std::vector<OrderCommand> sub_cmds;
    sub_cmds.reserve(subset.size());
    for (const auto& r : subset) {
      const size_t idx = r.data.at("_orig_idx").get<size_t>();
      sub_cmds.push_back(read_res.commands[idx]);
    }
    std::string run_err;
    ExecutionRecord b_rec = run_in_memory_commands(manifest, manifest.baseline_spec, RunSide::Baseline, sub_cmds, run_err);
    if (!run_err.empty()) return false;
    ExecutionRecord c_rec = run_in_memory_commands(manifest, manifest.candidate_spec, RunSide::Candidate, sub_cmds, run_err);
    if (!run_err.empty()) return false;
    const ReportModel ob = verdict_engine.Evaluate(manifest, b_rec, c_rec, evaluator);
    return BridgeOrderBookReport(ob, "orderbook").verdict == target_verdict;
  };

  replaydelta::core::TraceReduceConfig red_cfg;
  red_cfg.dep_key_field = "order_id";
  red_cfg.max_evaluations = 500;
  const replaydelta::core::TraceReduceResult red_res =
      replaydelta::core::TraceReducer::Reduce(cmd_records, red_cfg, predicate);

  if (!red_res.reproduced_original) {
    error = "Original OrderBook divergence did not reproduce in-memory";
    return false;
  }

  // Materialize runnable reduced_input.mcap and reduced_case.json into out_dir!
  std::error_code ec;
  std::filesystem::create_directories(out_dir, ec);
  if (ec) {
    error = "Failed creating output directory: " + ec.message();
    return false;
  }

  std::vector<RdOrderFixtureRecord> reduced_mcap_recs;
  reduced_mcap_recs.reserve(red_res.reduced_records.size());
  uint32_t seq_num = 1;
  for (const auto& r : red_res.reduced_records) {
    const size_t idx = r.data.at("_orig_idx").get<size_t>();
    const auto& cmd = read_res.commands[idx];
    RdOrderFixtureRecord fr;
    fr.mcap_seq = seq_num++;
    fr.log_time_ns = cmd.raw_log_ns;
    fr.biz_seq = cmd.biz_seq;
    fr.cmd_type = cmd.cmd_type;
    fr.order_id = cmd.order_id;
    fr.side = cmd.side;
    fr.price_ticks = cmd.price_ticks;
    fr.qty_lots = cmd.qty_lots;
    reduced_mcap_recs.push_back(std::move(fr));
  }

  const std::filesystem::path reduced_mcap = out_dir / "reduced_input.mcap";
  McapFixtureOptions mcap_opts;
  mcap_opts.channel_topic = manifest.input_channel;
  if (!McapFixtureWriter::WriteRdOrderMessages(reduced_mcap, mcap_opts, reduced_mcap_recs, error)) {
    return false;
  }

  const auto reduced_sha = replaydelta::core::sha256_file_hex(reduced_mcap, error);
  if (!reduced_sha.has_value()) {
    return false;
  }

  CaseManifest reduced_manifest = manifest;
  reduced_manifest.case_id = manifest.case_id + "_reduced";
  reduced_manifest.description = "Minimized runnable reproduction of " + manifest.case_id +
                                 " (" + std::to_string(red_res.original_record_count) + " -> " +
                                 std::to_string(red_res.reduced_record_count) + " commands)";
  reduced_manifest.input_archive_path = "reduced_input.mcap";
  reduced_manifest.input_sha256 = *reduced_sha;
  reduced_manifest.input_codec = InputCodec::RdOrderMcapV1;

  const std::filesystem::path reduced_case_json = out_dir / "reduced_case.json";
  {
    std::ofstream out(reduced_case_json, std::ios::binary | std::ios::trunc);
    if (!out) {
      error = "Failed opening reduced_case.json for write";
      return false;
    }
    const std::string body = to_json(reduced_manifest).dump(2) + "\n";
    out.write(body.data(), static_cast<std::streamsize>(body.size()));
    if (!out.good()) {
      error = "Failed writing reduced_case.json";
      return false;
    }
  }

  // Re-verify directly on the written runnable reduced_case.json!
  replaydelta::core::DiffReport verified_report;
  if (!CompareOrderBookCase(reduced_case_json, verified_report, error)) {
    return false;
  }
  if (verified_report.verdict != target_verdict) {
    error = "Minimized OrderBook archive did not reproduce target verdict '" +
            std::string(replaydelta::core::to_string(target_verdict)) + "' on re-run (got '" +
            std::string(replaydelta::core::to_string(verified_report.verdict)) + "')";
    return false;
  }

  out_report = std::move(verified_report);
  out_report.mode = "reduce";
  replaydelta::core::ReductionSummary rs;
  rs.reproduced_original = red_res.reproduced_original;
  rs.reduced_verified = (out_report.verdict == target_verdict);
  rs.original_record_count = red_res.original_record_count;
  rs.reduced_record_count = red_res.reduced_record_count;
  rs.evaluations = red_res.evaluations;
  rs.reduced_output_path = replaydelta::core::PathToUtf8(reduced_case_json);
  rs.kept_original_lines = red_res.kept_original_lines;
  out_report.reduction = std::move(rs);
  return true;
}

} // namespace replaydelta::adapters::orderbook
