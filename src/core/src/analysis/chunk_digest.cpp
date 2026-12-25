#include "replaydelta/core/analysis/chunk_digest.hpp"

#include "replaydelta/core/model/json_codecs.hpp"
#include "replaydelta/core/pipeline/trace_aligner.hpp"
#include "replaydelta/core/util/sha256.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace replaydelta::core::analysis {
namespace {

nlohmann::json canonical_command_json(const OrderCommand& cmd) {
  return nlohmann::json{
      {"input_pos", cmd.input_pos},
      {"biz_seq", cmd.biz_seq},
      {"order_id", cmd.order_id},
      {"cmd_type", std::string(to_string(cmd.cmd_type))},
      {"side", std::string(to_string(cmd.side))},
      {"price_ticks", cmd.price_ticks},
      {"qty_lots", cmd.qty_lots}};
}

nlohmann::json canonical_event_json(const TraceEvent& ev) {
  // Align logical equality with TraceAligner::EventsLogicallyEqual (exclude non-normative detail prose).
  return nlohmann::json{
      {"input_pos", ev.input_pos},
      {"output_ordinal", ev.output_ordinal},
      {"biz_seq", ev.biz_seq},
      {"event_kind", std::string(to_string(ev.event_kind))},
      {"subject_order_id", ev.subject_order_id},
      {"counterparty_order_id", ev.counterparty_order_id},
      {"price_ticks", ev.price_ticks},
      {"qty_lots", ev.qty_lots}};
}

nlohmann::json canonical_marker_json(const CommandEndMarker& m) {
  return nlohmann::json{
      {"input_pos", m.input_pos},
      {"biz_seq", m.biz_seq},
      {"end_status", std::string(to_string(m.end_status))},
      {"emitted_event_count", m.emitted_event_count},
      {"source_read_status", m.source_read_status}};
}

ExecutionRecord slice_record_to_range(const ExecutionRecord& rec,
                                      uint64_t start_pos,
                                      uint64_t end_pos) {
  ExecutionRecord sub;
  sub.schema_version = rec.schema_version;
  sub.case_id = rec.case_id;
  sub.input_sha256 = rec.input_sha256;
  sub.build_info = rec.build_info;
  sub.effective_config = rec.effective_config;
  sub.mcap_read_ok = rec.mcap_read_ok;
  sub.mcap_read_error = rec.mcap_read_error;
  sub.has_clean_eof_summary = rec.has_clean_eof_summary;
  sub.has_truncated_tail = rec.has_truncated_tail;
  for (const auto& c : rec.actual_consumed_sequence) {
    if (c.input_pos >= start_pos && c.input_pos <= end_pos) {
      sub.actual_consumed_sequence.push_back(c);
    }
  }
  for (const auto& e : rec.events) {
    if (e.input_pos >= start_pos && e.input_pos <= end_pos) {
      sub.events.push_back(e);
    }
  }
  for (const auto& m : rec.end_markers) {
    if (m.input_pos >= start_pos && m.input_pos <= end_pos) {
      sub.end_markers.push_back(m);
    }
  }
  for (const auto& s : rec.state_samples) {
    if (s.after_input_pos >= start_pos && s.after_input_pos <= end_pos) {
      sub.state_samples.push_back(s);
    }
  }
  return sub;
}

std::string summarize_event(const TraceEvent& ev) {
  return std::string(to_string(ev.event_kind)) + "(" + ev.subject_order_id + "->" +
         ev.counterparty_order_id + ", px=" + std::to_string(ev.price_ticks) +
         ", qty=" + std::to_string(ev.qty_lots) + ")";
}

} // namespace

std::vector<ChunkDigest> ChunkDigester::ComputeChunkDigests(
    const ExecutionRecord& record,
    size_t chunk_size,
    const std::vector<uint64_t>& checkpoint_positions) {
  std::vector<ChunkDigest> digests;
  if (record.actual_consumed_sequence.empty()) {
    return digests;
  }
  const size_t effective_chunk_size = chunk_size == 0 ? kDefaultChunkSize : chunk_size;

  std::unordered_set<uint64_t> cp_set(checkpoint_positions.begin(), checkpoint_positions.end());

  std::unordered_map<uint64_t, std::vector<const TraceEvent*>> events_by_pos;
  for (const auto& ev : record.events) {
    events_by_pos[ev.input_pos].push_back(&ev);
  }
  for (auto& [pos, vec] : events_by_pos) {
    std::sort(vec.begin(), vec.end(), [](const TraceEvent* a, const TraceEvent* b) {
      return a->output_ordinal < b->output_ordinal;
    });
  }

  std::unordered_map<uint64_t, const CommandEndMarker*> marker_by_pos;
  for (const auto& m : record.end_markers) {
    marker_by_pos[m.input_pos] = &m;
  }

  std::unordered_map<uint64_t, std::vector<const StateSample*>> samples_by_pos;
  for (const auto& s : record.state_samples) {
    samples_by_pos[s.after_input_pos].push_back(&s);
  }

  const auto& cmds = record.actual_consumed_sequence;
  size_t idx = 0;
  size_t chunk_idx = 0;

  while (idx < cmds.size()) {
    const size_t start_idx = idx;
    size_t count = 0;
    while (idx < cmds.size()) {
      const uint64_t cur_pos = cmds[idx].input_pos;
      ++idx;
      ++count;
      if (count >= effective_chunk_size || cp_set.count(cur_pos) > 0) {
        break;
      }
    }
    const size_t end_idx = idx; // exclusive

    nlohmann::json cmd_arr = nlohmann::json::array();
    nlohmann::json ev_arr = nlohmann::json::array();
    nlohmann::json marker_arr = nlohmann::json::array();
    size_t event_count = 0;

    for (size_t i = start_idx; i < end_idx; ++i) {
      const OrderCommand& c = cmds[i];
      cmd_arr.push_back(canonical_command_json(c));
      auto ev_it = events_by_pos.find(c.input_pos);
      if (ev_it != events_by_pos.end()) {
        for (const TraceEvent* ev : ev_it->second) {
          ev_arr.push_back(canonical_event_json(*ev));
          ++event_count;
        }
      }
      auto m_it = marker_by_pos.find(c.input_pos);
      if (m_it != marker_by_pos.end()) {
        marker_arr.push_back(canonical_marker_json(*m_it->second));
      }
    }

    const uint64_t start_pos = cmds[start_idx].input_pos;
    const uint64_t end_pos = cmds[end_idx - 1].input_pos;
    nlohmann::json samples_arr = nlohmann::json::array();
    bool has_sample = false;
    for (size_t i = start_idx; i < end_idx; ++i) {
      auto s_it = samples_by_pos.find(cmds[i].input_pos);
      if (s_it != samples_by_pos.end()) {
        for (const StateSample* sp : s_it->second) {
          samples_arr.push_back(to_json(*sp));
          has_sample = true;
        }
      }
    }

    nlohmann::json chunk_payload{
        {"chunk_index", chunk_idx},
        {"start_pos", start_pos},
        {"end_pos", end_pos},
        {"mcap_read_ok", record.mcap_read_ok},
        {"has_truncated_tail", record.has_truncated_tail},
        {"has_clean_eof_summary", record.has_clean_eof_summary},
        {"commands", std::move(cmd_arr)},
        {"events", std::move(ev_arr)},
        {"end_markers", std::move(marker_arr)},
        {"state_samples", std::move(samples_arr)}};

    ChunkDigest d;
    d.chunk_index = chunk_idx++;
    d.start_pos = start_pos;
    d.end_pos = end_pos;
    d.command_count = count;
    d.event_count = event_count;
    d.has_end_state_sample = has_sample;
    d.digest_sha256 = sha256_hex(chunk_payload.dump());
    digests.push_back(std::move(d));
  }

  return digests;
}

ChunkDiffLocation BlockDiffLocator::LocateFirstDivergentChunk(
    const ExecutionRecord& baseline,
    const ExecutionRecord& candidate,
    size_t chunk_size,
    const std::vector<uint64_t>& checkpoint_positions) {
  ChunkDiffLocation loc;
  const auto b_chunks = ChunkDigester::ComputeChunkDigests(baseline, chunk_size, checkpoint_positions);
  const auto c_chunks = ChunkDigester::ComputeChunkDigests(candidate, chunk_size, checkpoint_positions);
  loc.total_baseline_chunks = b_chunks.size();
  loc.total_candidate_chunks = c_chunks.size();

  const size_t min_chunks = std::min(b_chunks.size(), c_chunks.size());
  size_t div_idx = min_chunks;
  for (size_t i = 0; i < min_chunks; ++i) {
    if (b_chunks[i].digest_sha256 != c_chunks[i].digest_sha256) {
      div_idx = i;
      break;
    }
    ++loc.chunks_skipped;
  }

  if (div_idx == min_chunks && b_chunks.size() == c_chunks.size()) {
    loc.diverged = false;
    return loc;
  }

  loc.diverged = true;
  loc.first_divergent_chunk_index = div_idx;

  if (div_idx >= b_chunks.size() || div_idx >= c_chunks.size()) {
    loc.diff_kind = "ChunkLengthDiff";
    loc.field_name = "chunk_count";
    loc.baseline_value = std::to_string(b_chunks.size());
    loc.candidate_value = std::to_string(c_chunks.size());
    if (div_idx < b_chunks.size()) {
      loc.chunk_start_pos = b_chunks[div_idx].start_pos;
      loc.chunk_end_pos = b_chunks[div_idx].end_pos;
      loc.baseline_chunk_sha256 = b_chunks[div_idx].digest_sha256;
      loc.first_diff_input_pos = b_chunks[div_idx].start_pos;
    } else {
      loc.chunk_start_pos = c_chunks[div_idx].start_pos;
      loc.chunk_end_pos = c_chunks[div_idx].end_pos;
      loc.candidate_chunk_sha256 = c_chunks[div_idx].digest_sha256;
      loc.first_diff_input_pos = c_chunks[div_idx].start_pos;
    }
    return loc;
  }

  loc.chunk_start_pos = std::min(b_chunks[div_idx].start_pos, c_chunks[div_idx].start_pos);
  loc.chunk_end_pos = std::max(b_chunks[div_idx].end_pos, c_chunks[div_idx].end_pos);
  loc.baseline_chunk_sha256 = b_chunks[div_idx].digest_sha256;
  loc.candidate_chunk_sha256 = c_chunks[div_idx].digest_sha256;

  // Expand ONLY the first divergent chunk using TraceAligner-equivalent slot comparison.
  const ExecutionRecord b_slice = slice_record_to_range(baseline, loc.chunk_start_pos, loc.chunk_end_pos);
  const ExecutionRecord c_slice = slice_record_to_range(candidate, loc.chunk_start_pos, loc.chunk_end_pos);

  std::unordered_map<uint64_t, const OrderCommand*> b_cmd_map, c_cmd_map;
  for (const auto& c : b_slice.actual_consumed_sequence) b_cmd_map[c.input_pos] = &c;
  for (const auto& c : c_slice.actual_consumed_sequence) c_cmd_map[c.input_pos] = &c;

  std::unordered_map<uint64_t, std::vector<const TraceEvent*>> b_ev_map, c_ev_map;
  for (const auto& e : b_slice.events) b_ev_map[e.input_pos].push_back(&e);
  for (const auto& e : c_slice.events) c_ev_map[e.input_pos].push_back(&e);
  for (auto& [_, v] : b_ev_map) {
    std::sort(v.begin(), v.end(), [](const TraceEvent* a, const TraceEvent* b) {
      return a->output_ordinal < b->output_ordinal;
    });
  }
  for (auto& [_, v] : c_ev_map) {
    std::sort(v.begin(), v.end(), [](const TraceEvent* a, const TraceEvent* b) {
      return a->output_ordinal < b->output_ordinal;
    });
  }

  std::unordered_map<uint64_t, const CommandEndMarker*> b_m_map, c_m_map;
  for (const auto& m : b_slice.end_markers) b_m_map[m.input_pos] = &m;
  for (const auto& m : c_slice.end_markers) c_m_map[m.input_pos] = &m;

  // Iterate ONLY over actual observed input_pos values (sorted & deduplicated) to prevent
  // sparse large-pos hangs and uint64_t UINT64_MAX wrap-around infinite loops.
  std::vector<uint64_t> observed_positions;
  observed_positions.reserve(b_cmd_map.size() + c_cmd_map.size() + 4);
  for (const auto& [p, _] : b_cmd_map) observed_positions.push_back(p);
  for (const auto& [p, _] : c_cmd_map) observed_positions.push_back(p);
  for (const auto& [p, _] : b_ev_map) observed_positions.push_back(p);
  for (const auto& [p, _] : c_ev_map) observed_positions.push_back(p);
  for (const auto& [p, _] : b_m_map) observed_positions.push_back(p);
  for (const auto& [p, _] : c_m_map) observed_positions.push_back(p);
  std::sort(observed_positions.begin(), observed_positions.end());
  observed_positions.erase(
      std::unique(observed_positions.begin(), observed_positions.end()),
      observed_positions.end());

  for (const uint64_t pos : observed_positions) {
    const auto b_cit = b_cmd_map.find(pos);
    const auto c_cit = c_cmd_map.find(pos);
    if (b_cit == b_cmd_map.end() && c_cit == c_cmd_map.end()) {
      continue;
    }
    if (b_cit == b_cmd_map.end() || c_cit == c_cmd_map.end() ||
        !TraceAligner::CommandsLogicallyEqual(*b_cit->second, *c_cit->second)) {
      loc.first_diff_input_pos = pos;
      loc.diff_kind = "InputDiff";
      loc.field_name = "order_command";
      loc.baseline_value = b_cit != b_cmd_map.end() ? b_cit->second->order_id : "<missing>";
      loc.candidate_value = c_cit != c_cmd_map.end() ? c_cit->second->order_id : "<missing>";
      loc.baseline_locator = b_cit != b_cmd_map.end() ? b_cit->second->raw_locator : "";
      loc.candidate_locator = c_cit != c_cmd_map.end() ? c_cit->second->raw_locator : "";
      return loc;
    }

    const auto& bevs = b_ev_map[pos];
    const auto& cevs = c_ev_map[pos];
    const size_t min_ev = std::min(bevs.size(), cevs.size());
    for (size_t j = 0; j < min_ev; ++j) {
      if (!TraceAligner::EventsLogicallyEqual(*bevs[j], *cevs[j]) ||
          bevs[j]->biz_seq != cevs[j]->biz_seq) {
        loc.first_diff_input_pos = pos;
        loc.first_diff_output_ordinal = bevs[j]->output_ordinal;
        loc.diff_kind = "EventDiff";
        if (bevs[j]->counterparty_order_id != cevs[j]->counterparty_order_id) {
          loc.field_name = "counterparty_order_id";
          loc.baseline_value = bevs[j]->counterparty_order_id;
          loc.candidate_value = cevs[j]->counterparty_order_id;
        } else if (bevs[j]->qty_lots != cevs[j]->qty_lots) {
          loc.field_name = "qty_lots";
          loc.baseline_value = std::to_string(bevs[j]->qty_lots);
          loc.candidate_value = std::to_string(cevs[j]->qty_lots);
        } else if (bevs[j]->price_ticks != cevs[j]->price_ticks) {
          loc.field_name = "price_ticks";
          loc.baseline_value = std::to_string(bevs[j]->price_ticks);
          loc.candidate_value = std::to_string(cevs[j]->price_ticks);
        } else if (bevs[j]->biz_seq != cevs[j]->biz_seq) {
          loc.field_name = "biz_seq";
          loc.baseline_value = std::to_string(bevs[j]->biz_seq);
          loc.candidate_value = std::to_string(cevs[j]->biz_seq);
        } else {
          loc.field_name = "event";
          loc.baseline_value = summarize_event(*bevs[j]);
          loc.candidate_value = summarize_event(*cevs[j]);
        }
        loc.baseline_locator = bevs[j]->raw_locator;
        loc.candidate_locator = cevs[j]->raw_locator;
        return loc;
      }
    }
    if (bevs.size() != cevs.size()) {
      loc.first_diff_input_pos = pos;
      loc.first_diff_output_ordinal = static_cast<uint32_t>(min_ev);
      loc.diff_kind = "EventDiff";
      loc.field_name = "event_count";
      loc.baseline_value = std::to_string(bevs.size());
      loc.candidate_value = std::to_string(cevs.size());
      loc.baseline_locator = b_cit->second->raw_locator;
      loc.candidate_locator = c_cit->second->raw_locator;
      return loc;
    }

    const auto b_mit = b_m_map.find(pos);
    const auto c_mit = c_m_map.find(pos);
    const bool bm_ok = (b_mit != b_m_map.end());
    const bool cm_ok = (c_mit != c_m_map.end());
    if (bm_ok != cm_ok || (bm_ok && *b_mit->second != *c_mit->second)) {
      loc.first_diff_input_pos = pos;
      loc.diff_kind = "EndMarkerDiff";
      loc.field_name = "end_status";
      loc.baseline_value = bm_ok ? std::string(to_string(b_mit->second->end_status)) : "<missing>";
      loc.candidate_value = cm_ok ? std::string(to_string(c_mit->second->end_status)) : "<missing>";
      loc.baseline_locator = b_cit->second->raw_locator;
      loc.candidate_locator = c_cit->second->raw_locator;
      return loc;
    }
  }

  // Fallback: chunk-end StateSample difference.
  loc.first_diff_input_pos = loc.chunk_end_pos;
  loc.diff_kind = "StateSampleDiff";
  loc.field_name = "end_state_sample";
  loc.baseline_value = loc.baseline_chunk_sha256;
  loc.candidate_value = loc.candidate_chunk_sha256;
  return loc;
}

} // namespace replaydelta::core::analysis
