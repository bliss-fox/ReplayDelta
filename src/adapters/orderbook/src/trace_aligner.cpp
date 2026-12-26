#include "replaydelta/adapters/orderbook/trace_aligner.hpp"

#include <algorithm>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>

namespace replaydelta::adapters::orderbook {
namespace {

std::string format_finding_id(const char* prefix, size_t one_based_index) {
  std::ostringstream oss;
  oss << prefix << std::setw(3) << std::setfill('0') << one_based_index;
  return oss.str();
}

uint64_t compute_clean_prefix_count(
    const ExecutionRecord& rec,
    const std::map<uint64_t, CommandEndMarker>& markers_by_pos,
    const std::map<uint64_t, std::vector<TraceEvent>>& events_by_pos,
    const std::set<uint64_t>& duplicate_marker_positions) {
  uint64_t clean = 0;
  for (size_t i = 0; i < rec.actual_consumed_sequence.size(); ++i) {
    const uint64_t expected_pos = static_cast<uint64_t>(i + 1);
    if (rec.actual_consumed_sequence[i].input_pos != expected_pos) {
      break;
    }
    if (duplicate_marker_positions.count(expected_pos) > 0) {
      break;
    }
    auto it = markers_by_pos.find(expected_pos);
    if (it == markers_by_pos.end()) {
      break;
    }
    if (it->second.end_status == CommandEndStatus::Aborted ||
        it->second.end_status == CommandEndStatus::MissingEndMarker) {
      break;
    }
    const auto ev_it = events_by_pos.find(expected_pos);
    const size_t actual_ev_count = (ev_it != events_by_pos.end()) ? ev_it->second.size() : 0;
    if (static_cast<size_t>(it->second.emitted_event_count) != actual_ev_count) {
      break;
    }
    ++clean;
  }
  return clean;
}

bool pos_in_spans(uint64_t pos, const std::vector<UnknownSpan>& spans) {
  for (const auto& s : spans) {
    if (pos >= s.start_pos && pos <= s.end_pos) {
      return true;
    }
  }
  return false;
}

} // namespace

bool TraceAligner::CommandsLogicallyEqual(const OrderCommand& a, const OrderCommand& b) {
  return a.order_id == b.order_id &&
         a.biz_seq == b.biz_seq &&
         a.cmd_type == b.cmd_type &&
         a.side == b.side &&
         a.price_ticks == b.price_ticks &&
         a.qty_lots == b.qty_lots;
}

bool TraceAligner::EventsLogicallyEqual(const TraceEvent& a, const TraceEvent& b) {
  return a.output_ordinal == b.output_ordinal &&
         a.event_kind == b.event_kind &&
         a.subject_order_id == b.subject_order_id &&
         a.counterparty_order_id == b.counterparty_order_id &&
         a.price_ticks == b.price_ticks &&
         a.qty_lots == b.qty_lots;
}

AlignmentResult TraceAligner::Align(const ExecutionRecord& baseline,
                                    const ExecutionRecord& candidate) const {
  AlignmentResult res;

  std::map<uint64_t, std::vector<TraceEvent>> b_events_by_pos;
  for (const auto& ev : baseline.events) {
    b_events_by_pos[ev.input_pos].push_back(ev);
  }
  std::map<uint64_t, std::vector<TraceEvent>> c_events_by_pos;
  for (const auto& ev : candidate.events) {
    c_events_by_pos[ev.input_pos].push_back(ev);
  }

  std::map<uint64_t, CommandEndMarker> b_markers_by_pos;
  std::set<uint64_t> b_dup_markers;
  for (const auto& m : baseline.end_markers) {
    auto [it, inserted] = b_markers_by_pos.emplace(m.input_pos, m);
    if (!inserted) {
      b_dup_markers.insert(m.input_pos);
    }
  }
  std::map<uint64_t, CommandEndMarker> c_markers_by_pos;
  std::set<uint64_t> c_dup_markers;
  for (const auto& m : candidate.end_markers) {
    auto [it, inserted] = c_markers_by_pos.emplace(m.input_pos, m);
    if (!inserted) {
      c_dup_markers.insert(m.input_pos);
    }
  }

  const uint64_t b_len = static_cast<uint64_t>(baseline.actual_consumed_sequence.size());
  const uint64_t c_len = static_cast<uint64_t>(candidate.actual_consumed_sequence.size());
  const uint64_t max_consumed = std::max(b_len, c_len);

  const uint64_t b_clean = compute_clean_prefix_count(baseline, b_markers_by_pos, b_events_by_pos, b_dup_markers);
  const uint64_t c_clean = compute_clean_prefix_count(candidate, c_markers_by_pos, c_events_by_pos, c_dup_markers);

  const bool b_complete = baseline.mcap_read_ok &&
                          baseline.has_clean_eof_summary &&
                          !baseline.has_truncated_tail &&
                          (b_clean == b_len);
  const bool c_complete = candidate.mcap_read_ok &&
                          candidate.has_clean_eof_summary &&
                          !candidate.has_truncated_tail &&
                          (c_clean == c_len);

  auto append_incomplete_side_span = [&](const std::string& side_name,
                                         const ExecutionRecord& rec,
                                         const std::map<uint64_t, CommandEndMarker>& markers,
                                         const std::map<uint64_t, std::vector<TraceEvent>>& evs_by_pos,
                                         const std::set<uint64_t>& dup_markers,
                                         uint64_t clean_cnt) {
    const uint64_t rec_len = static_cast<uint64_t>(rec.actual_consumed_sequence.size());
    if (!rec.mcap_read_ok) {
      UnknownSpan span;
      span.side = side_name;
      span.start_pos = 1;
      span.end_pos = std::max<uint64_t>(1, max_consumed);
      span.reason = UnknownReason::NoMessageIndex;
      span.detail = rec.mcap_read_error.empty()
                        ? "Input archive container or message index read failed"
                        : rec.mcap_read_error;
      span.raw_locator = "ReadDiagnostic#side=" + side_name + ",mcap_read_ok=false";
      res.unknown_intervals.push_back(std::move(span));
      return;
    }

    if (rec.has_clean_eof_summary && !rec.has_truncated_tail && clean_cnt == rec_len) {
      return;
    }

    UnknownSpan span;
    span.side = side_name;

    if (clean_cnt < rec_len) {
      span.start_pos = clean_cnt + 1;
      span.end_pos = std::max<uint64_t>({span.start_pos, max_consumed, rec_len});
      auto mit = markers.find(span.start_pos);
      const auto evit = evs_by_pos.find(span.start_pos);
      const size_t actual_ev_count = (evit != evs_by_pos.end()) ? evit->second.size() : 0;
      if (dup_markers.count(span.start_pos) > 0) {
        span.reason = UnknownReason::MissingEndMarker;
        span.detail = "Duplicate CommandEndMarker at input_pos=" + std::to_string(span.start_pos) +
                      "; subsequent tail unconfirmed";
      } else if (mit != markers.end() && mit->second.end_status == CommandEndStatus::Aborted) {
        span.reason = UnknownReason::AbortedCommand;
        span.detail = "Command at input_pos=" + std::to_string(span.start_pos) +
                      " ended with Aborted status; subsequent tail unconfirmed";
      } else if (mit != markers.end() &&
                 mit->second.end_status != CommandEndStatus::MissingEndMarker &&
                 static_cast<size_t>(mit->second.emitted_event_count) != actual_ev_count) {
        span.reason = UnknownReason::MissingEndMarker;
        span.detail = "CommandEndMarker emitted_event_count (" +
                      std::to_string(mit->second.emitted_event_count) +
                      ") disagrees with observed event count (" +
                      std::to_string(actual_ev_count) + ") at input_pos=" +
                      std::to_string(span.start_pos) + "; lost or extra events";
      } else {
        span.reason = UnknownReason::MissingEndMarker;
        span.detail = "Missing CommandEndMarker at input_pos=" + std::to_string(span.start_pos) +
                      " and missing EndOfRun summary";
      }
      span.raw_locator = rec.actual_consumed_sequence[static_cast<size_t>(clean_cnt)].raw_locator;
    } else {
      if (clean_cnt < max_consumed) {
        span.start_pos = clean_cnt + 1;
        span.end_pos = max_consumed;
      } else {
        span.start_pos = std::max<uint64_t>(1, max_consumed);
        span.end_pos = std::max<uint64_t>(1, max_consumed);
      }
      span.reason = rec.has_truncated_tail ? UnknownReason::TruncatedTail : UnknownReason::MissingEndMarker;
      if (rec.has_truncated_tail && !rec.has_clean_eof_summary) {
        span.detail = "Truncated trailing JSONL line and missing EndOfRun summary";
      } else if (rec.has_truncated_tail) {
        span.detail = "Truncated trailing JSONL line detected in execution stream";
      } else {
        span.detail = "Execution stream terminated without EndOfRun summary";
      }
      if (span.start_pos >= 1 && span.start_pos <= rec_len) {
        span.raw_locator = rec.actual_consumed_sequence[static_cast<size_t>(span.start_pos - 1)].raw_locator;
      } else if (!rec.actual_consumed_sequence.empty()) {
        span.raw_locator = rec.actual_consumed_sequence.back().raw_locator;
      } else {
        span.raw_locator = "ExecutionStream#side=" + side_name + ",eof";
      }
    }

    res.unknown_intervals.push_back(std::move(span));
  };

  if (!baseline.mcap_read_ok || !candidate.mcap_read_ok) {
    res.observed_prefix_start = 0;
    res.observed_prefix_end = 0;
    append_incomplete_side_span("Baseline", baseline, b_markers_by_pos, b_events_by_pos, b_dup_markers, b_clean);
    append_incomplete_side_span("Candidate", candidate, c_markers_by_pos, c_events_by_pos, c_dup_markers, c_clean);
  } else if (b_complete && c_complete) {
    // Both sides finished cleanly (whether equal or unequal lengths).
    res.observed_prefix_end = max_consumed;
    res.observed_prefix_start = (max_consumed > 0) ? 1 : 0;
  } else {
    const uint64_t valid_prefix_end = std::min(b_clean, c_clean);
    res.observed_prefix_end = valid_prefix_end;
    res.observed_prefix_start = (valid_prefix_end > 0) ? 1 : 0;
    append_incomplete_side_span("Baseline", baseline, b_markers_by_pos, b_events_by_pos, b_dup_markers, b_clean);
    append_incomplete_side_span("Candidate", candidate, c_markers_by_pos, c_events_by_pos, c_dup_markers, c_clean);
  }

  for (size_t i = 0; i < res.unknown_intervals.size(); ++i) {
    res.unknown_intervals[i].finding_id = format_finding_id("UNK-", i + 1);
    if (res.unknown_intervals[i].side == "Baseline") {
      res.baseline_unknown_spans.push_back(res.unknown_intervals[i]);
    } else if (res.unknown_intervals[i].side == "Candidate") {
      res.candidate_unknown_spans.push_back(res.unknown_intervals[i]);
    } else {
      res.baseline_unknown_spans.push_back(res.unknown_intervals[i]);
      res.candidate_unknown_spans.push_back(res.unknown_intervals[i]);
    }
  }

  res.aligned_slots.reserve(static_cast<size_t>(max_consumed));
  for (uint64_t pos = 1; pos <= max_consumed; ++pos) {
    AlignedSlot slot;
    slot.input_pos = pos;
    slot.in_observed_prefix = (res.observed_prefix_start > 0 &&
                               pos >= res.observed_prefix_start &&
                               pos <= res.observed_prefix_end);

    if (pos <= b_len) {
      slot.baseline_cmd = baseline.actual_consumed_sequence[static_cast<size_t>(pos - 1)];
      auto ev_it = b_events_by_pos.find(pos);
      if (ev_it != b_events_by_pos.end()) {
        slot.baseline_events = ev_it->second;
      }
      auto m_it = b_markers_by_pos.find(pos);
      if (m_it != b_markers_by_pos.end()) {
        slot.baseline_end_marker = m_it->second;
      } else {
        CommandEndMarker missing;
        missing.input_pos = pos;
        missing.biz_seq = slot.baseline_cmd->biz_seq;
        missing.end_status = CommandEndStatus::MissingEndMarker;
        missing.emitted_event_count = static_cast<uint32_t>(slot.baseline_events.size());
        missing.source_read_status = "missing_end_marker";
        slot.baseline_end_marker = std::move(missing);
        slot.notes.push_back("Baseline missing CommandEndMarker");
      }
    }

    if (pos <= c_len) {
      slot.candidate_cmd = candidate.actual_consumed_sequence[static_cast<size_t>(pos - 1)];
      auto ev_it = c_events_by_pos.find(pos);
      if (ev_it != c_events_by_pos.end()) {
        slot.candidate_events = ev_it->second;
      }
      auto m_it = c_markers_by_pos.find(pos);
      if (m_it != c_markers_by_pos.end()) {
        slot.candidate_end_marker = m_it->second;
      } else {
        CommandEndMarker missing;
        missing.input_pos = pos;
        missing.biz_seq = slot.candidate_cmd->biz_seq;
        missing.end_status = CommandEndStatus::MissingEndMarker;
        missing.emitted_event_count = static_cast<uint32_t>(slot.candidate_events.size());
        missing.source_read_status = "missing_end_marker";
        slot.candidate_end_marker = std::move(missing);
        slot.notes.push_back("Candidate missing CommandEndMarker");
      }
    }

    slot.valid_zero_output =
        slot.baseline_cmd.has_value() &&
        slot.candidate_cmd.has_value() &&
        slot.baseline_end_marker.has_value() &&
        slot.candidate_end_marker.has_value() &&
        slot.baseline_end_marker->end_status == CommandEndStatus::Completed &&
        slot.candidate_end_marker->end_status == CommandEndStatus::Completed &&
        slot.baseline_end_marker->emitted_event_count == 0 &&
        slot.candidate_end_marker->emitted_event_count == 0 &&
        slot.baseline_events.empty() &&
        slot.candidate_events.empty() &&
        b_dup_markers.count(pos) == 0 &&
        c_dup_markers.count(pos) == 0;

    if (slot.valid_zero_output) {
      slot.notes.push_back("ValidZeroOutput");
    }

    const bool in_unknown = pos_in_spans(pos, res.unknown_intervals);
    if (in_unknown) {
      slot.slot_status = SlotStatus::IncompleteOrUnknown;
    } else if (!slot.baseline_cmd.has_value() || !slot.candidate_cmd.has_value() ||
               !CommandsLogicallyEqual(*slot.baseline_cmd, *slot.candidate_cmd)) {
      slot.slot_status = SlotStatus::InputMismatch;
    } else {
      bool events_equal = (slot.baseline_events.size() == slot.candidate_events.size());
      if (events_equal) {
        for (size_t k = 0; k < slot.baseline_events.size(); ++k) {
          if (!EventsLogicallyEqual(slot.baseline_events[k], slot.candidate_events[k])) {
            events_equal = false;
            break;
          }
        }
      }
      if (!events_equal) {
        slot.slot_status = SlotStatus::OutputDiverged;
      } else if (slot.valid_zero_output) {
        slot.slot_status = SlotStatus::ValidZeroOutput;
      } else {
        slot.slot_status = SlotStatus::Matched;
      }
    }

    res.aligned_slots.push_back(std::move(slot));
  }

  return res;
}

} // namespace replaydelta::adapters::orderbook
