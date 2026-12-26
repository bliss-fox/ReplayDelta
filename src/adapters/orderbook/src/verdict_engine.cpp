#include "replaydelta/adapters/orderbook/verdict_engine.hpp"

#include "replaydelta/adapters/orderbook/trace_aligner.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>

namespace replaydelta::adapters::orderbook {
namespace {

std::string format_id(const char* prefix, size_t one_based) {
  std::ostringstream oss;
  oss << prefix << std::setw(3) << std::setfill('0') << one_based;
  return oss.str();
}

std::string summarize_event(const TraceEvent& ev) {
  std::ostringstream oss;
  oss << "pos=" << ev.input_pos << "#" << ev.output_ordinal
      << " " << to_string(ev.event_kind)
      << "(" << ev.subject_order_id;
  if (!ev.counterparty_order_id.empty()) {
    oss << "->" << ev.counterparty_order_id;
  }
  oss << ", px=" << ev.price_ticks
      << ", qty=" << ev.qty_lots << ")";
  return oss.str();
}

std::string summarize_queue_levels(const std::vector<PriceLevelSnapshot>& levels) {
  if (levels.empty()) {
    return "[]";
  }
  std::ostringstream oss;
  oss << "[";
  for (size_t i = 0; i < levels.size(); ++i) {
    if (i > 0) {
      oss << ", ";
    }
    oss << levels[i].price_ticks << ":" << levels[i].total_qty << "{";
    for (size_t j = 0; j < levels[i].orders.size(); ++j) {
      if (j > 0) {
        oss << ",";
      }
      oss << levels[i].orders[j].order_id << "#" << levels[i].orders[j].biz_seq
          << "=" << levels[i].orders[j].active_qty;
    }
    oss << "}";
  }
  oss << "]";
  return oss.str();
}

OrderCommand make_missing_command(uint64_t pos) {
  OrderCommand cmd;
  cmd.input_pos = pos;
  cmd.biz_seq = 0;
  cmd.order_id = "<EOF / missing>";
  cmd.cmd_type = CommandType::NewLimit;
  cmd.side = OrderSide::None;
  cmd.price_ticks = 0;
  cmd.qty_lots = 0;
  cmd.raw_log_ns = 0;
  cmd.raw_mcap_seq = 0;
  cmd.raw_locator = "<EOF / missing>";
  return cmd;
}

const StateSample* find_end_of_run_sample(const ExecutionRecord& rec) {
  for (auto it = rec.state_samples.rbegin(); it != rec.state_samples.rend(); ++it) {
    if (it->sample_point == SamplePoint::EndOfRun) {
      return &(*it);
    }
  }
  return nullptr;
}

std::vector<std::string> collect_event_context(const std::vector<TraceEvent>& all_events,
                                               uint64_t target_pos,
                                               uint32_t target_ord,
                                               bool before) {
  std::vector<std::string> out;
  for (const auto& ev : all_events) {
    const bool is_before = (ev.input_pos < target_pos) ||
                           (ev.input_pos == target_pos && ev.output_ordinal < target_ord);
    const bool is_after = (ev.input_pos > target_pos) ||
                          (ev.input_pos == target_pos && ev.output_ordinal > target_ord);
    if (before && is_before) {
      out.push_back(summarize_event(ev));
    } else if (!before && is_after) {
      out.push_back(summarize_event(ev));
      if (out.size() >= 2) {
        break;
      }
    }
  }
  if (before && out.size() > 2) {
    out.erase(out.begin(), out.end() - 2);
  }
  return out;
}

std::optional<ObservableDiff> find_first_event_diff_in_slots(
    const std::vector<AlignedSlot>& slots,
    uint64_t prefix_start,
    uint64_t prefix_end,
    const ExecutionRecord& baseline,
    const std::string& baseline_exec_path,
    const std::string& candidate_exec_path) {
  if (prefix_start == 0 || prefix_end < prefix_start) {
    return std::nullopt;
  }

  for (const auto& slot : slots) {
    if (slot.input_pos < prefix_start || slot.input_pos > prefix_end) {
      continue;
    }

    const size_t max_ev = std::max(slot.baseline_events.size(), slot.candidate_events.size());
    for (size_t i = 0; i < max_ev; ++i) {
      const bool has_b = i < slot.baseline_events.size();
      const bool has_c = i < slot.candidate_events.size();
      if (!has_b || !has_c) {
        ObservableDiff diff;
        diff.finding_id = "DIFF-OBS-001";
        diff.input_pos = slot.input_pos;
        diff.output_ordinal = has_b ? slot.baseline_events[i].output_ordinal
                                    : slot.candidate_events[i].output_ordinal;
        diff.field_name = "event_presence";
        diff.baseline_value = has_b ? summarize_event(slot.baseline_events[i]) : "<missing>";
        diff.candidate_value = has_c ? summarize_event(slot.candidate_events[i]) : "<missing>";
        diff.baseline_locator = has_b ? slot.baseline_events[i].raw_locator
                                      : (baseline_exec_path + "#input_pos=" + std::to_string(slot.input_pos));
        diff.candidate_locator = has_c ? slot.candidate_events[i].raw_locator
                                       : (candidate_exec_path + "#input_pos=" + std::to_string(slot.input_pos));
        diff.context_before = collect_event_context(baseline.events, slot.input_pos, diff.output_ordinal, true);
        diff.context_after = collect_event_context(baseline.events, slot.input_pos, diff.output_ordinal, false);
        return diff;
      }

      const TraceEvent& bev = slot.baseline_events[i];
      const TraceEvent& cev = slot.candidate_events[i];

      auto make_diff = [&](const std::string& field,
                           const std::string& b_val,
                           const std::string& c_val) -> ObservableDiff {
        ObservableDiff diff;
        diff.finding_id = "DIFF-OBS-001";
        diff.input_pos = slot.input_pos;
        diff.output_ordinal = bev.output_ordinal;
        diff.field_name = field;
        diff.baseline_value = b_val;
        diff.candidate_value = c_val;
        diff.baseline_locator = bev.raw_locator;
        diff.candidate_locator = cev.raw_locator;
        diff.context_before = collect_event_context(baseline.events, slot.input_pos, bev.output_ordinal, true);
        diff.context_after = collect_event_context(baseline.events, slot.input_pos, bev.output_ordinal, false);
        return diff;
      };

      if (bev.event_kind != cev.event_kind) {
        return make_diff("event_kind",
                         std::string(to_string(bev.event_kind)),
                         std::string(to_string(cev.event_kind)));
      }
      if (bev.subject_order_id != cev.subject_order_id) {
        return make_diff("subject_order_id", bev.subject_order_id, cev.subject_order_id);
      }
      if (bev.counterparty_order_id != cev.counterparty_order_id) {
        return make_diff("counterparty_order_id", bev.counterparty_order_id, cev.counterparty_order_id);
      }
      if (bev.price_ticks != cev.price_ticks) {
        return make_diff("price_ticks", std::to_string(bev.price_ticks), std::to_string(cev.price_ticks));
      }
      if (bev.qty_lots != cev.qty_lots) {
        return make_diff("qty_lots", std::to_string(bev.qty_lots), std::to_string(cev.qty_lots));
      }
      if (bev.biz_seq != cev.biz_seq) {
        return make_diff("biz_seq", std::to_string(bev.biz_seq), std::to_string(cev.biz_seq));
      }
    }

    if (slot.baseline_end_marker.has_value() && slot.candidate_end_marker.has_value() &&
        slot.baseline_end_marker->end_status != slot.candidate_end_marker->end_status) {
      ObservableDiff diff;
      diff.finding_id = "DIFF-OBS-001";
      diff.input_pos = slot.input_pos;
      diff.output_ordinal = 0;
      diff.field_name = "end_status";
      diff.baseline_value = std::string(to_string(slot.baseline_end_marker->end_status));
      diff.candidate_value = std::string(to_string(slot.candidate_end_marker->end_status));
      diff.baseline_locator = slot.baseline_cmd.has_value() ? slot.baseline_cmd->raw_locator : baseline_exec_path;
      diff.candidate_locator = slot.candidate_cmd.has_value() ? slot.candidate_cmd->raw_locator : candidate_exec_path;
      return diff;
    }
  }

  return std::nullopt;
}

std::string build_recommendation(AttributionStatus status,
                                 const std::vector<UnknownSpan>& unknown_intervals,
                                 const std::vector<InvariantViolation>& baseline_violations,
                                 const std::vector<InvariantViolation>& candidate_violations) {
  switch (status) {
    case AttributionStatus::InsufficientEvidence: {
      bool has_no_index = false;
      for (const auto& u : unknown_intervals) {
        if (u.reason == UnknownReason::NoMessageIndex) {
          has_no_index = true;
          break;
        }
      }
      if (has_no_index) {
        return "Rebuild the MCAP archive with a message index, or rerun with FileOrder / BizSeqOrder read order; "
               "do not infer zero fills or input reordering from an unindexed archive.";
      }
      return "Inspect the interruption points in unknown_intervals (MissingEndMarker / TruncatedTail / "
             "AbortedCommand), fix the abnormal termination so both runs emit a complete EndOfRun stream, "
             "and rerun the comparison.";
    }
    case AttributionStatus::InputMismatchAndInsufficientEvidence:
      return "Align both sides on BizSeqOrder to eliminate prefix input reordering, and resolve the truncated tail "
             "or missing CommandEndMarker so attribution runs on complete, identical inputs.";
    case AttributionStatus::SuspendedInputMismatch:
      return "Align both sides on BizSeqOrder and rerun (eliminating FileOrder vs LogTimeOrder reordering), "
             "then verify identical actual_consumed_sequence before attributing matching-logic differences.";
    case AttributionStatus::ComparableDivergence: {
      bool has_fifo = false;
      bool has_pro_rata = false;
      for (const auto& v : candidate_violations) {
        if (v.kind == InvariantViolationKind::FifoPriorityViolation) {
          has_fifo = true;
        } else if (v.kind == InvariantViolationKind::ProRataFormulaViolation) {
          has_pro_rata = true;
        }
      }
      for (const auto& v : baseline_violations) {
        if (v.kind == InvariantViolationKind::FifoPriorityViolation) {
          has_fifo = true;
        } else if (v.kind == InvariantViolationKind::ProRataFormulaViolation) {
          has_pro_rata = true;
        }
      }
      if (has_pro_rata) {
        return "Independent pro-rata verification detected ProRataFormulaViolation: check per-order allocations "
               "against the active-resting-quantity ratio formula and explicit rounding policy so equal splits "
               "or rounding bugs are not masked by total-quantity conservation.";
      }
      if (has_fifo) {
        return "Inspect same-price FIFO queue ordering around the input slot identified by first_observable_diff "
               "(compare the expected earliest resting order against the filled order reported in "
               "FifoPriorityViolation).";
      }
      return "Minimize or step-debug around the input slot and field diff identified by first_observable_diff "
             "to compare matching logic across both sides.";
    }
    case AttributionStatus::BothBuildsViolatedInvariant:
    case AttributionStatus::SingleBuildViolatedInvariant: {
      bool has_pro_rata = false;
      for (const auto& v : candidate_violations) {
        if (v.kind == InvariantViolationKind::ProRataFormulaViolation) {
          has_pro_rata = true;
        }
      }
      for (const auto& v : baseline_violations) {
        if (v.kind == InvariantViolationKind::ProRataFormulaViolation) {
          has_pro_rata = true;
        }
      }
      if (has_pro_rata) {
        return "Independent pro-rata verification detected ProRataFormulaViolation: check the resting-quantity "
               "ratio allocation formula and rounding policy.";
      }
      return "Audit each violating order in OrderAccounting against conservation "
             "(q_accepted == q_filled + reported_active_qty + q_cancelled) and state mapping "
             "(reported_active_qty == independent_active_qty), focusing on post-cancel residual quantity "
             "mapping (raw_open_qty).";
    }
    case AttributionStatus::ComparableMatch:
      return "Consumed input sequence, observable events, independent invariants, and sampled book state match "
             "on both sides; declare varied parameters explicitly when testing alternate policies or edge cases.";
  }
  return "";
}

} // namespace

bool VerdictEngine::ValidateExecutionRecordsMatchManifest(
    const CaseManifest& manifest,
    const ExecutionRecord& baseline,
    const ExecutionRecord& candidate,
    std::string& error,
    bool require_non_empty_identity) {
  auto check_side = [&](const char* side_name, const ExecutionRecord& rec) -> bool {
    if (require_non_empty_identity) {
      if (rec.case_id.empty()) {
        error = std::string(side_name) + " execution stream is missing case_id";
        return false;
      }
      if (rec.input_sha256.empty()) {
        error = std::string(side_name) + " execution stream is missing input_sha256";
        return false;
      }
    }
    if (!manifest.case_id.empty() && !rec.case_id.empty() && rec.case_id != manifest.case_id) {
      error = std::string("CaseIdMismatch: ") + side_name + " execution stream case_id ('" +
              rec.case_id + "') does not match manifest case_id ('" + manifest.case_id + "')";
      return false;
    }
    if (!manifest.input_sha256.empty() && !rec.input_sha256.empty() &&
        rec.input_sha256 != manifest.input_sha256) {
      error = std::string("InputSha256Mismatch: ") + side_name +
              " execution stream input_sha256 ('" + rec.input_sha256 +
              "') does not match manifest input_sha256 ('" + manifest.input_sha256 + "')";
      return false;
    }
    return true;
  };
  if (!check_side("Baseline", baseline) || !check_side("Candidate", candidate)) {
    return false;
  }
  if (!baseline.case_id.empty() && !candidate.case_id.empty() &&
      baseline.case_id != candidate.case_id) {
    error = "CaseIdMismatch: Baseline case_id ('" + baseline.case_id +
            "') disagrees with Candidate case_id ('" + candidate.case_id + "')";
    return false;
  }
  if (!baseline.input_sha256.empty() && !candidate.input_sha256.empty() &&
      baseline.input_sha256 != candidate.input_sha256) {
    error = "InputSha256Mismatch: Baseline input_sha256 ('" + baseline.input_sha256 +
            "') disagrees with Candidate input_sha256 ('" + candidate.input_sha256 + "')";
    return false;
  }
  return true;
}

ReportModel VerdictEngine::Evaluate(const CaseManifest& manifest,
                                    const ExecutionRecord& baseline,
                                    const ExecutionRecord& candidate,
                                    const IInvariantEvaluator& invariant_evaluator) const {
  ReportModel model;
  model.schema_version = std::string(kReportSchemaVersion);
  model.case_id = manifest.case_id;
  model.case_sha256 = manifest.case_sha256;
  model.input_sha256 = manifest.input_sha256;
  model.description = manifest.description;
  model.declared_varied_keys = manifest.declared_varied_keys;
  model.expected_invariants = manifest.expected_invariants;

  model.baseline_meta.build_info = baseline.build_info;
  model.baseline_meta.effective_config = baseline.effective_config;
  model.baseline_meta.mcap_read_ok = baseline.mcap_read_ok;
  model.baseline_meta.mcap_read_error = baseline.mcap_read_error;
  model.baseline_meta.has_clean_eof_summary = baseline.has_clean_eof_summary;
  model.baseline_meta.has_truncated_tail = baseline.has_truncated_tail;

  model.candidate_meta.build_info = candidate.build_info;
  model.candidate_meta.effective_config = candidate.effective_config;
  model.candidate_meta.mcap_read_ok = candidate.mcap_read_ok;
  model.candidate_meta.mcap_read_error = candidate.mcap_read_error;
  model.candidate_meta.has_clean_eof_summary = candidate.has_clean_eof_summary;
  model.candidate_meta.has_truncated_tail = candidate.has_truncated_tail;

  TraceAligner aligner;
  AlignmentResult alignment = aligner.Align(baseline, candidate);
  std::string identity_err;
  if (!ValidateExecutionRecordsMatchManifest(manifest, baseline, candidate, identity_err, false)) {
    UnknownSpan id_span;
    id_span.finding_id = "UNK-ID-001";
    id_span.side = "Joint";
    id_span.start_pos = 1;
    id_span.end_pos = std::max<uint64_t>(
        1, std::max(baseline.actual_consumed_sequence.size(),
                    candidate.actual_consumed_sequence.size()));
    id_span.reason = UnknownReason::NoMessageIndex;
    id_span.detail = identity_err;
    id_span.raw_locator = "RunHeader#identity_binding";
    alignment.unknown_intervals.push_back(std::move(id_span));
    alignment.observed_prefix_start = 0;
    alignment.observed_prefix_end = 0;
  }
  model.observed_prefix_start = alignment.observed_prefix_start;
  model.observed_prefix_end = alignment.observed_prefix_end;
  model.unknown_intervals = std::move(alignment.unknown_intervals);
  model.aligned_slots = std::move(alignment.aligned_slots);
  model.evidence_completeness = model.unknown_intervals.empty()
                                    ? EvidenceCompleteness::Complete
                                    : EvidenceCompleteness::IncompleteEvidence;

  // Per-side independent invariant evaluation.
  InvariantEvaluationResult b_inv =
      invariant_evaluator.Evaluate(baseline, alignment.baseline_unknown_spans);
  InvariantEvaluationResult c_inv =
      invariant_evaluator.Evaluate(candidate, alignment.candidate_unknown_spans);

  model.baseline_accounting = std::move(b_inv.order_accountings);
  model.baseline_violations = std::move(b_inv.violations);
  for (size_t i = 0; i < model.baseline_violations.size(); ++i) {
    model.baseline_violations[i].run_side = RunSide::Baseline;
    if (model.baseline_violations[i].finding_id.empty()) {
      model.baseline_violations[i].finding_id = format_id("INV-B-", i + 1);
    }
  }

  model.candidate_accounting = std::move(c_inv.order_accountings);
  model.candidate_violations = std::move(c_inv.violations);
  for (size_t i = 0; i < model.candidate_violations.size(); ++i) {
    model.candidate_violations[i].run_side = RunSide::Candidate;
    if (model.candidate_violations[i].finding_id.empty()) {
      model.candidate_violations[i].finding_id = format_id("INV-C-", i + 1);
    }
  }

  // Gate C & D: Prefix input consistency & evidence completeness.
  if (!baseline.mcap_read_ok || !candidate.mcap_read_ok) {
    model.prefix_input_status = PrefixInputStatus::UnreadableInput;
  } else {
    model.prefix_input_status = PrefixInputStatus::AllObservedMatch;
    if (model.observed_prefix_start > 0 && model.observed_prefix_end >= model.observed_prefix_start) {
      for (uint64_t pos = model.observed_prefix_start; pos <= model.observed_prefix_end; ++pos) {
        const bool has_b = pos <= static_cast<uint64_t>(baseline.actual_consumed_sequence.size());
        const bool has_c = pos <= static_cast<uint64_t>(candidate.actual_consumed_sequence.size());
        if (!has_b || !has_c) {
          InputDiff diff;
          diff.finding_id = "DIFF-IN-001";
          diff.input_pos = pos;
          diff.baseline_cmd = has_b ? baseline.actual_consumed_sequence[static_cast<size_t>(pos - 1)]
                                    : make_missing_command(pos);
          diff.candidate_cmd = has_c ? candidate.actual_consumed_sequence[static_cast<size_t>(pos - 1)]
                                     : make_missing_command(pos);
          diff.baseline_locator = diff.baseline_cmd.raw_locator;
          diff.candidate_locator = diff.candidate_cmd.raw_locator;
          model.first_input_diff = std::move(diff);
          model.prefix_input_status = PrefixInputStatus::PrefixInputMismatch;
          break;
        }
        const OrderCommand& b_cmd = baseline.actual_consumed_sequence[static_cast<size_t>(pos - 1)];
        const OrderCommand& c_cmd = candidate.actual_consumed_sequence[static_cast<size_t>(pos - 1)];
        if (!TraceAligner::CommandsLogicallyEqual(b_cmd, c_cmd)) {
          InputDiff diff;
          diff.finding_id = "DIFF-IN-001";
          diff.input_pos = pos;
          diff.baseline_cmd = b_cmd;
          diff.candidate_cmd = c_cmd;
          diff.baseline_locator = b_cmd.raw_locator;
          diff.candidate_locator = c_cmd.raw_locator;
          model.first_input_diff = std::move(diff);
          model.prefix_input_status = PrefixInputStatus::PrefixInputMismatch;
          break;
        }
      }
    }
  }

  // Queue order visibility status at EndOfRun.
  const StateSample* b_eor = (baseline.mcap_read_ok && baseline.has_clean_eof_summary)
                                 ? find_end_of_run_sample(baseline)
                                 : nullptr;
  const StateSample* c_eor = (candidate.mcap_read_ok && candidate.has_clean_eof_summary)
                                 ? find_end_of_run_sample(candidate)
                                 : nullptr;
  if (b_eor == nullptr || c_eor == nullptr) {
    model.queue_order_comparison_status = QueueOrderComparisonStatus::NotSampled;
  } else if (b_eor->visibility_scope == VisibilityScope::TotalsOnly ||
             c_eor->visibility_scope == VisibilityScope::TotalsOnly) {
    model.queue_order_comparison_status = QueueOrderComparisonStatus::UnknownTotalsOnly;
  } else if (b_eor->bid_queue_levels == c_eor->bid_queue_levels &&
             b_eor->ask_queue_levels == c_eor->ask_queue_levels) {
    model.queue_order_comparison_status = QueueOrderComparisonStatus::Matched;
  } else {
    model.queue_order_comparison_status = QueueOrderComparisonStatus::Diverged;
  }

  // Locate earliest observable diff within valid observed prefix (excluding UnknownSpan).
  if (baseline.mcap_read_ok && candidate.mcap_read_ok) {
    uint64_t scan_end = model.observed_prefix_end;
    if (model.first_input_diff.has_value() &&
        (model.first_input_diff->baseline_cmd.raw_locator == "<EOF / missing>" ||
         model.first_input_diff->candidate_cmd.raw_locator == "<EOF / missing>")) {
      scan_end = model.first_input_diff->input_pos > 0 ? model.first_input_diff->input_pos - 1 : 0;
    }
    model.first_observable_diff = find_first_event_diff_in_slots(
        model.aligned_slots,
        model.observed_prefix_start,
        scan_end,
        baseline,
        "baseline",
        "candidate");
  }

  // Joint verdict synthesis (non-masking).
  if (model.prefix_input_status == PrefixInputStatus::UnreadableInput) {
    model.comparability_verdict = ComparabilityVerdict::IncompleteEvidence;
    model.attribution_status = AttributionStatus::InsufficientEvidence;
  } else if (model.prefix_input_status == PrefixInputStatus::PrefixInputMismatch &&
             model.evidence_completeness == EvidenceCompleteness::IncompleteEvidence) {
    model.comparability_verdict = ComparabilityVerdict::InputMismatchAndIncompleteEvidence;
    model.attribution_status = AttributionStatus::InputMismatchAndInsufficientEvidence;
  } else if (model.prefix_input_status == PrefixInputStatus::PrefixInputMismatch &&
             model.evidence_completeness == EvidenceCompleteness::Complete) {
    model.comparability_verdict = ComparabilityVerdict::InputOrderMismatch;
    model.attribution_status = AttributionStatus::SuspendedInputMismatch;
  } else if (model.prefix_input_status == PrefixInputStatus::AllObservedMatch &&
             model.evidence_completeness == EvidenceCompleteness::IncompleteEvidence) {
    model.comparability_verdict = ComparabilityVerdict::IncompleteEvidence;
    model.attribution_status = AttributionStatus::InsufficientEvidence;
  } else {
    // Gate E: Fully comparable.
    model.comparability_verdict = ComparabilityVerdict::Comparable;

    if (!model.first_observable_diff.has_value() && b_eor != nullptr && c_eor != nullptr) {
      auto make_sample_diff = [&](const std::string& field,
                                  const std::string& b_val,
                                  const std::string& c_val) -> ObservableDiff {
        ObservableDiff diff;
        diff.finding_id = "DIFF-OBS-001";
        diff.input_pos = b_eor->after_input_pos;
        diff.output_ordinal = 0;
        diff.field_name = field;
        diff.baseline_value = b_val;
        diff.candidate_value = c_val;
        diff.baseline_locator = "baseline#EndOfRun";
        diff.candidate_locator = "candidate#EndOfRun";
        return diff;
      };

      if (b_eor->total_bid_qty != c_eor->total_bid_qty) {
        model.first_observable_diff = make_sample_diff(
            "total_bid_qty",
            std::to_string(b_eor->total_bid_qty),
            std::to_string(c_eor->total_bid_qty));
      } else if (b_eor->total_ask_qty != c_eor->total_ask_qty) {
        model.first_observable_diff = make_sample_diff(
            "total_ask_qty",
            std::to_string(b_eor->total_ask_qty),
            std::to_string(c_eor->total_ask_qty));
      } else if (model.queue_order_comparison_status == QueueOrderComparisonStatus::Diverged) {
        if (b_eor->bid_queue_levels != c_eor->bid_queue_levels) {
          model.first_observable_diff = make_sample_diff(
              "bid_queue_levels",
              summarize_queue_levels(b_eor->bid_queue_levels),
              summarize_queue_levels(c_eor->bid_queue_levels));
        } else {
          model.first_observable_diff = make_sample_diff(
              "ask_queue_levels",
              summarize_queue_levels(b_eor->ask_queue_levels),
              summarize_queue_levels(c_eor->ask_queue_levels));
        }
      }
    }

    if (model.first_observable_diff.has_value()) {
      model.attribution_status = AttributionStatus::ComparableDivergence;
    } else if (!model.baseline_violations.empty() && !model.candidate_violations.empty()) {
      model.attribution_status = AttributionStatus::BothBuildsViolatedInvariant;
    } else if (!model.baseline_violations.empty() || !model.candidate_violations.empty()) {
      model.attribution_status = AttributionStatus::SingleBuildViolatedInvariant;
    } else {
      model.attribution_status = AttributionStatus::ComparableMatch;
    }
  }

  model.exit_code = attribution_exit_code(model.attribution_status);
  model.recommended_next_experiment = build_recommendation(
      model.attribution_status,
      model.unknown_intervals,
      model.baseline_violations,
      model.candidate_violations);

  const bool rule_exploration =
      (baseline.effective_config.rule_version != candidate.effective_config.rule_version) ||
      (baseline.effective_config.rule_version == "pro_rata_by_resting_v1") ||
      (candidate.effective_config.rule_version == "pro_rata_by_resting_v1") ||
      (std::find(manifest.declared_varied_keys.begin(),
                 manifest.declared_varied_keys.end(),
                 "rule_version") != manifest.declared_varied_keys.end());
  if (rule_exploration) {
    model.exploration_boundary_note =
        "External-feedback isolation and scope boundary: replaying a fixed external order sequence only answers "
        "how the same orders allocate under an alternate rule; it excludes behavioral feedback (order amendments "
        "or cancellations after observing early fills) and must not be used to evaluate market fairness without "
        "a closed-loop behavioral model regenerating the order flow.";
  }
  return model;
}

} // namespace replaydelta::adapters::orderbook
