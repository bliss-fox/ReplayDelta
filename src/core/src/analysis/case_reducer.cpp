#include "replaydelta/core/analysis/case_reducer.hpp"

#include <algorithm>
#include <chrono>
#include <map>
#include <queue>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace replaydelta::core::analysis {
namespace {

bool has_any_rejection(const ReportModel& report) {
  for (const auto& slot : report.aligned_slots) {
    if (slot.baseline_end_marker.has_value() &&
        slot.baseline_end_marker->end_status == CommandEndStatus::Rejected) {
      return true;
    }
    if (slot.candidate_end_marker.has_value() &&
        slot.candidate_end_marker->end_status == CommandEndStatus::Rejected) {
      return true;
    }
  }
  return false;
}

bool report_has_final_convergence(const ReportModel& report) {
  if (report.queue_order_comparison_status != QueueOrderComparisonStatus::Matched) {
    return false;
  }
  if (report.baseline_accounting.size() != report.candidate_accounting.size()) {
    return false;
  }
  std::map<std::string, int64_t> b_filled;
  std::map<std::string, int64_t> c_filled;
  for (const auto& a : report.baseline_accounting) {
    b_filled[a.order_id] = a.q_filled;
  }
  for (const auto& a : report.candidate_accounting) {
    c_filled[a.order_id] = a.q_filled;
  }
  return b_filled == c_filled;
}

const OrderCommand* find_slot_command(const ReportModel& report, uint64_t input_pos) {
  for (const auto& slot : report.aligned_slots) {
    if (slot.input_pos == input_pos) {
      if (slot.baseline_cmd.has_value()) {
        return &(*slot.baseline_cmd);
      }
      if (slot.candidate_cmd.has_value()) {
        return &(*slot.candidate_cmd);
      }
    }
  }
  return nullptr;
}

bool subset_is_structurally_valid(const std::vector<OrderCommand>& cmds) {
  std::unordered_set<std::string> created_orders;
  std::unordered_set<uint64_t> seen_biz_seq;
  for (const auto& cmd : cmds) {
    if (cmd.biz_seq == 0 || !seen_biz_seq.insert(cmd.biz_seq).second) {
      return false;
    }
    if (cmd.cmd_type == CommandType::NewLimit) {
      if (!created_orders.insert(cmd.order_id).second) {
        return false;
      }
    } else if (cmd.cmd_type == CommandType::Cancel) {
      if (created_orders.find(cmd.order_id) == created_orders.end()) {
        return false;
      }
    }
  }
  return true;
}

std::vector<OrderCommand> materialize_subset(const std::vector<OrderCommand>& all_cmds,
                                             const std::vector<bool>& keep) {
  std::vector<OrderCommand> out;
  out.reserve(all_cmds.size());
  uint64_t pos = 1;
  for (size_t i = 0; i < all_cmds.size(); ++i) {
    if (keep[i]) {
      OrderCommand c = all_cmds[i];
      c.input_pos = pos++;
      out.push_back(std::move(c));
    }
  }
  return out;
}

} // namespace

std::optional<FailureSignature> FailureSignature::ExtractFromReport(
    const ReportModel& report,
    bool require_final_convergence) {
  if (report.attribution_status == AttributionStatus::ComparableMatch) {
    return std::nullopt;
  }
  FailureSignature sig;
  sig.attribution_status = report.attribution_status;
  sig.require_final_convergence = require_final_convergence;
  sig.allow_rejections = has_any_rejection(report);

  if (!report.candidate_violations.empty()) {
    const auto& v = report.candidate_violations.front();
    sig.violation_kind = v.kind;
    sig.violation_side = RunSide::Candidate;
    sig.anchor_order_id = v.order_id;
    sig.anchor_biz_seq = v.biz_seq;
  } else if (!report.baseline_violations.empty()) {
    const auto& v = report.baseline_violations.front();
    sig.violation_kind = v.kind;
    sig.violation_side = RunSide::Baseline;
    sig.anchor_order_id = v.order_id;
    sig.anchor_biz_seq = v.biz_seq;
  }

  if (report.first_observable_diff.has_value()) {
    sig.diff_field_name = report.first_observable_diff->field_name;
    if (sig.anchor_order_id.empty()) {
      const OrderCommand* cmd = find_slot_command(report, report.first_observable_diff->input_pos);
      if (cmd != nullptr) {
        sig.anchor_order_id = cmd->order_id;
        sig.anchor_biz_seq = cmd->biz_seq;
      }
    }
  } else if (report.first_input_diff.has_value()) {
    sig.diff_field_name = "input_order";
    if (sig.anchor_order_id.empty()) {
      sig.anchor_order_id = report.first_input_diff->baseline_cmd.order_id;
      sig.anchor_biz_seq = report.first_input_diff->baseline_cmd.biz_seq;
    }
  }

  if (sig.anchor_order_id.empty() && sig.anchor_biz_seq == 0 && !sig.violation_kind.has_value()) {
    return std::nullopt;
  }
  return sig;
}

bool FailureSignature::Matches(const ReportModel& report, bool* out_drifted) const {
  if (out_drifted != nullptr) {
    *out_drifted = false;
  }

  // Reject category drift into unexpected OrderRejected errors.
  if (!allow_rejections && has_any_rejection(report)) {
    if (out_drifted != nullptr) {
      *out_drifted = true;
    }
    return false;
  }

  if (report.attribution_status == AttributionStatus::ComparableMatch) {
    return false;
  }

  if (report.attribution_status != attribution_status) {
    if (out_drifted != nullptr) {
      *out_drifted = true;
    }
    return false;
  }

  if (require_final_convergence && !report_has_final_convergence(report)) {
    return false;
  }

  if (violation_kind.has_value()) {
    const auto& vlist = (violation_side.has_value() && *violation_side == RunSide::Baseline)
                            ? report.baseline_violations
                            : report.candidate_violations;
    bool found_matching_violation = false;
    for (const auto& v : vlist) {
      if (v.kind == *violation_kind &&
          (anchor_order_id.empty() || v.order_id == anchor_order_id) &&
          (anchor_biz_seq == 0 || v.biz_seq == anchor_biz_seq)) {
        found_matching_violation = true;
        break;
      }
    }
    if (!found_matching_violation) {
      if (out_drifted != nullptr && (!report.candidate_violations.empty() || !report.baseline_violations.empty())) {
        *out_drifted = true;
      }
      return false;
    }
  }

  if (!diff_field_name.empty()) {
    if (diff_field_name == "input_order") {
      if (!report.first_input_diff.has_value()) {
        return false;
      }
    } else {
      if (!report.first_observable_diff.has_value()) {
        return false;
      }
      if (report.first_observable_diff->field_name != diff_field_name) {
        if (out_drifted != nullptr) {
          *out_drifted = true;
        }
        return false;
      }
      if (!violation_kind.has_value() && (!anchor_order_id.empty() || anchor_biz_seq != 0)) {
        const OrderCommand* cmd = find_slot_command(report, report.first_observable_diff->input_pos);
        if (cmd == nullptr ||
            (!anchor_order_id.empty() && cmd->order_id != anchor_order_id) ||
            (anchor_biz_seq != 0 && cmd->biz_seq != anchor_biz_seq)) {
          if (out_drifted != nullptr) {
            *out_drifted = true;
          }
          return false;
        }
      }
    }
  }

  return true;
}

bool DependencyDag::IsStrictlyAcyclic() const {
  for (const auto& e : edges) {
    if (e.from_index >= e.to_index || e.to_index >= node_count) {
      return false;
    }
  }
  return true;
}

std::vector<size_t> DependencyDag::AncestorClosure(const std::vector<size_t>& seeds) const {
  std::vector<bool> visited(node_count, false);
  std::queue<size_t> q;
  for (size_t s : seeds) {
    if (s < node_count && !visited[s]) {
      visited[s] = true;
      q.push(s);
    }
  }
  while (!q.empty()) {
    const size_t cur = q.front();
    q.pop();
    for (size_t p : parents[cur]) {
      if (!visited[p]) {
        visited[p] = true;
        q.push(p);
      }
    }
  }
  std::vector<size_t> out;
  for (size_t i = 0; i < node_count; ++i) {
    if (visited[i]) {
      out.push_back(i);
    }
  }
  return out;
}

std::vector<size_t> DependencyDag::DescendantClosure(const std::vector<size_t>& seeds) const {
  std::vector<bool> visited(node_count, false);
  std::queue<size_t> q;
  for (size_t s : seeds) {
    if (s < node_count && !visited[s]) {
      visited[s] = true;
      q.push(s);
    }
  }
  while (!q.empty()) {
    const size_t cur = q.front();
    q.pop();
    for (size_t c : children[cur]) {
      if (!visited[c]) {
        visited[c] = true;
        q.push(c);
      }
    }
  }
  std::vector<size_t> out;
  for (size_t i = 0; i < node_count; ++i) {
    if (visited[i]) {
      out.push_back(i);
    }
  }
  return out;
}

DependencyDag DependencyDagBuilder::Build(const ExecutionRecord& baseline_record,
                                          const std::vector<uint64_t>& checkpoint_positions,
                                          const std::vector<uint64_t>& restore_positions) {
  DependencyDag dag;
  const auto& cmds = baseline_record.actual_consumed_sequence;
  dag.node_count = cmds.size();
  dag.parents.resize(dag.node_count);
  dag.children.resize(dag.node_count);

  std::set<std::pair<size_t, size_t>> adj_dedup;
  std::set<std::tuple<size_t, size_t, std::string>> edge_dedup;
  auto add_edge = [&](size_t from, size_t to, std::string kind) {
    if (from >= to || to >= dag.node_count) {
      return; // Strictly enforce partial-order u < v -> guaranteed acyclic DAG.
    }
    if (edge_dedup.emplace(from, to, kind).second) {
      dag.edges.push_back(DependencyEdge{from, to, std::move(kind)});
    }
    if (adj_dedup.emplace(from, to).second) {
      dag.children[from].push_back(to);
      dag.parents[to].push_back(from);
    }
  };

  std::unordered_map<uint64_t, size_t> pos_to_idx;
  std::unordered_map<std::string, size_t> order_create_idx;
  std::unordered_map<std::string, int64_t> active_qty_by_order;
  std::unordered_map<uint64_t, std::vector<const TraceEvent*>> events_by_pos;

  for (const auto& ev : baseline_record.events) {
    events_by_pos[ev.input_pos].push_back(&ev);
  }

  std::unordered_set<uint64_t> cp_set(checkpoint_positions.begin(), checkpoint_positions.end());
  std::unordered_set<uint64_t> rs_set(restore_positions.begin(), restore_positions.end());
  std::vector<size_t> active_at_last_checkpoint;
  std::optional<size_t> last_checkpoint_idx;

  for (size_t i = 0; i < cmds.size(); ++i) {
    const auto& c = cmds[i];
    pos_to_idx[c.input_pos] = i;

    if (c.cmd_type == CommandType::NewLimit) {
      order_create_idx[c.order_id] = i;
      active_qty_by_order[c.order_id] = c.qty_lots;
    } else if (c.cmd_type == CommandType::Cancel) {
      auto it = order_create_idx.find(c.order_id);
      if (it != order_create_idx.end()) {
        add_edge(it->second, i, "new_to_cancel");
      }
    }

    auto ev_it = events_by_pos.find(c.input_pos);
    if (ev_it != events_by_pos.end()) {
      for (const TraceEvent* ev : ev_it->second) {
        if (ev->event_kind == TraceEventKind::Trade) {
          auto mit = order_create_idx.find(ev->counterparty_order_id);
          if (mit != order_create_idx.end()) {
            add_edge(mit->second, i, "maker_to_taker");
          }
          if (active_qty_by_order.count(ev->subject_order_id) > 0) {
            active_qty_by_order[ev->subject_order_id] -= ev->qty_lots;
          }
          if (active_qty_by_order.count(ev->counterparty_order_id) > 0) {
            active_qty_by_order[ev->counterparty_order_id] -= ev->qty_lots;
          }
        } else if (ev->event_kind == TraceEventKind::OrderCancelled) {
          active_qty_by_order[ev->subject_order_id] = 0;
        } else if (ev->event_kind == TraceEventKind::OrderRejected) {
          active_qty_by_order[ev->subject_order_id] = 0;
        }
      }
    }

    // Refined cross-checkpoint subset: capture ONLY orders still active at checkpoint_pos.
    if (c.cmd_type == CommandType::Checkpoint || cp_set.count(c.input_pos) > 0) {
      last_checkpoint_idx = i;
      active_at_last_checkpoint.clear();
      for (const auto& [oid, qty] : active_qty_by_order) {
        if (qty > 0) {
          auto cit = order_create_idx.find(oid);
          if (cit != order_create_idx.end()) {
            active_at_last_checkpoint.push_back(cit->second);
            add_edge(cit->second, i, "checkpoint_active_subset");
          }
        }
      }
    }
    if (c.cmd_type == CommandType::Restore || rs_set.count(c.input_pos) > 0) {
      if (last_checkpoint_idx.has_value()) {
        add_edge(*last_checkpoint_idx, i, "checkpoint_active_subset");
      }
      for (size_t active_idx : active_at_last_checkpoint) {
        add_edge(active_idx, i, "checkpoint_active_subset");
      }
    }
  }

  return dag;
}

ReductionOutcome PreservingReducer::Reduce(const std::vector<OrderCommand>& original_commands,
                                           const ExecutionRecord& baseline_record,
                                           const FailureSignature& target_signature,
                                           const ReductionEvalFn& eval_fn,
                                           const ReductionBudget& budget,
                                           const std::vector<uint64_t>& checkpoint_positions,
                                           const std::vector<uint64_t>& restore_positions) {
  const auto t0 = std::chrono::steady_clock::now();
  ReductionOutcome out;
  out.algorithm_name = "dag_preserving_reducer";
  out.original_command_count = original_commands.size();
  out.reduced_commands = original_commands;
  out.final_command_count = original_commands.size();

  auto budget_exhausted = [&]() -> bool {
    if (out.reruns >= budget.max_reruns) {
      return true;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t0)
                             .count();
    return elapsed >= budget.time_budget_ms;
  };

  auto test_candidate = [&](const std::vector<bool>& keep) -> bool {
    if (budget_exhausted()) {
      return false;
    }
    const auto sub = materialize_subset(original_commands, keep);
    if (sub.empty() || !subset_is_structurally_valid(sub)) {
      ++out.skipped_invalid_trials;
      return false;
    }
    ++out.reruns;
    const auto rep = eval_fn(sub);
    if (!rep.has_value()) {
      ++out.skipped_invalid_trials;
      return false;
    }
    bool drifted = false;
    if (target_signature.Matches(*rep, &drifted)) {
      return true;
    }
    if (drifted) {
      ++out.drift_rejections;
    }
    return false;
  };

  std::vector<bool> keep(original_commands.size(), true);
  if (!test_candidate(keep)) {
    out.succeeded = false;
    out.preserved_signature = false;
    out.elapsed_ms = std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - t0)
                         .count();
    return out;
  }

  out.succeeded = true;
  out.preserved_signature = true;

  const DependencyDag dag =
      DependencyDagBuilder::Build(baseline_record, checkpoint_positions, restore_positions);

  // Identify protected anchor index(es) by stable business identity.
  std::vector<size_t> anchor_indices;
  for (size_t i = 0; i < original_commands.size(); ++i) {
    const auto& c = original_commands[i];
    if ((target_signature.anchor_biz_seq != 0 && c.biz_seq == target_signature.anchor_biz_seq) ||
        (!target_signature.anchor_order_id.empty() && c.order_id == target_signature.anchor_order_id)) {
      anchor_indices.push_back(i);
    }
  }
  std::unordered_set<size_t> protected_set(anchor_indices.begin(), anchor_indices.end());

  // Step 1: Fast causal-closure leap (keep only causal ancestors of anchor(s), plus
  // any same-price/same-order trailing commands if final convergence is required).
  if (!anchor_indices.empty() && dag.node_count == original_commands.size()) {
    std::vector<size_t> seeds = anchor_indices;
    if (target_signature.require_final_convergence) {
      // Include all commands sharing price_ticks with any anchor ancestor so convergence
      // commands like S2 are retained on the first fast leap.
      const auto base_anc = dag.AncestorClosure(seeds);
      std::unordered_set<int64_t> relevant_prices;
      for (size_t idx : base_anc) {
        if (original_commands[idx].price_ticks > 0) {
          relevant_prices.insert(original_commands[idx].price_ticks);
        }
      }
      for (size_t i = 0; i < original_commands.size(); ++i) {
        if (relevant_prices.count(original_commands[i].price_ticks) > 0) {
          seeds.push_back(i);
        }
      }
    }
    const auto closure = dag.AncestorClosure(seeds);
    if (closure.size() < original_commands.size()) {
      std::vector<bool> leap_keep(original_commands.size(), false);
      for (size_t idx : closure) {
        leap_keep[idx] = true;
      }
      if (test_candidate(leap_keep)) {
        keep = std::move(leap_keep);
      }
    }
  }

  // Step 2: Dependency-preserving iterative elimination (chunk halving -> 1-minimal fixpoint).
  bool changed = true;
  while (changed && !budget_exhausted()) {
    changed = false;
    std::vector<size_t> removable;
    for (size_t i = 0; i < original_commands.size(); ++i) {
      if (keep[i] && protected_set.count(i) == 0) {
        removable.push_back(i);
      }
    }
    if (removable.empty()) {
      break;
    }

    // Try removing coarse chunks first for long traces.
    for (size_t chunk_sz = removable.size() / 2; chunk_sz >= 2 && !budget_exhausted(); chunk_sz /= 2) {
      for (size_t start = 0; start < removable.size() && !budget_exhausted(); start += chunk_sz) {
        const size_t end = std::min(removable.size(), start + chunk_sz);
        std::vector<size_t> batch;
        for (size_t j = start; j < end; ++j) {
          if (keep[removable[j]]) {
            batch.push_back(removable[j]);
          }
        }
        if (batch.empty()) {
          continue;
        }
        const auto desc = (dag.node_count == original_commands.size())
                              ? dag.DescendantClosure(batch)
                              : batch;
        bool touches_protected = false;
        for (size_t d : desc) {
          if (protected_set.count(d) > 0) {
            touches_protected = true;
            break;
          }
        }
        if (touches_protected) {
          ++out.skipped_invalid_trials;
          continue;
        }
        std::vector<bool> trial = keep;
        for (size_t d : desc) {
          trial[d] = false;
        }
        if (test_candidate(trial)) {
          keep = std::move(trial);
          changed = true;
        }
      }
    }

    // Single-node backward pass (removing trailing redundant commands first).
    for (auto it = removable.rbegin(); it != removable.rend() && !budget_exhausted(); ++it) {
      const size_t node = *it;
      if (!keep[node]) {
        continue;
      }
      const auto desc = (dag.node_count == original_commands.size())
                            ? dag.DescendantClosure({node})
                            : std::vector<size_t>{node};
      bool touches_protected = false;
      for (size_t d : desc) {
        if (protected_set.count(d) > 0) {
          touches_protected = true;
          break;
        }
      }
      if (touches_protected) {
        ++out.skipped_invalid_trials;
        continue;
      }
      std::vector<bool> trial = keep;
      for (size_t d : desc) {
        trial[d] = false;
      }
      if (test_candidate(trial)) {
        keep = std::move(trial);
        changed = true;
      }
    }
  }

  out.reduced_commands = materialize_subset(original_commands, keep);
  out.final_command_count = out.reduced_commands.size();
  out.elapsed_ms = std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - t0)
                       .count();
  return out;
}

ReductionOutcome DdminBaseline::Reduce(const std::vector<OrderCommand>& original_commands,
                                       const FailureSignature& target_signature,
                                       const ReductionEvalFn& eval_fn,
                                       const ReductionBudget& budget) {
  const auto t0 = std::chrono::steady_clock::now();
  ReductionOutcome out;
  out.algorithm_name = "ddmin_baseline";
  out.original_command_count = original_commands.size();
  out.reduced_commands = original_commands;
  out.final_command_count = original_commands.size();

  auto budget_exhausted = [&]() -> bool {
    if (out.reruns >= budget.max_reruns) {
      return true;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t0)
                             .count();
    return elapsed >= budget.time_budget_ms;
  };

  auto test_vec = [&](const std::vector<OrderCommand>& raw_sub) -> bool {
    if (budget_exhausted()) {
      return false;
    }
    if (raw_sub.empty() || !subset_is_structurally_valid(raw_sub)) {
      ++out.skipped_invalid_trials;
      return false;
    }
    std::vector<OrderCommand> sub = raw_sub;
    for (size_t i = 0; i < sub.size(); ++i) {
      sub[i].input_pos = static_cast<uint64_t>(i + 1);
    }
    ++out.reruns;
    const auto rep = eval_fn(sub);
    if (!rep.has_value()) {
      ++out.skipped_invalid_trials;
      return false;
    }
    bool drifted = false;
    if (target_signature.Matches(*rep, &drifted)) {
      return true;
    }
    if (drifted) {
      ++out.drift_rejections;
    }
    return false;
  };

  std::vector<OrderCommand> current = original_commands;
  if (!test_vec(current)) {
    out.succeeded = false;
    out.preserved_signature = false;
    out.elapsed_ms = std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - t0)
                         .count();
    return out;
  }

  out.succeeded = true;
  out.preserved_signature = true;

  size_t n = 2;
  while (current.size() >= 2 && !budget_exhausted()) {
    const size_t total = current.size();
    const size_t base_sz = total / n;
    const size_t rem = total % n;

    bool reduced = false;
    std::vector<std::pair<size_t, size_t>> ranges;
    ranges.reserve(n);
    size_t cursor = 0;
    for (size_t i = 0; i < n; ++i) {
      const size_t len = base_sz + (i < rem ? 1 : 0);
      ranges.emplace_back(cursor, cursor + len);
      cursor += len;
    }

    // 1. Reduce to subset.
    for (const auto& [lo, hi] : ranges) {
      if (budget_exhausted()) break;
      std::vector<OrderCommand> sub(current.begin() + static_cast<std::ptrdiff_t>(lo),
                                    current.begin() + static_cast<std::ptrdiff_t>(hi));
      if (test_vec(sub)) {
        current = std::move(sub);
        n = 2;
        reduced = true;
        break;
      }
    }
    if (reduced) {
      continue;
    }

    // 2. Reduce to complement.
    for (const auto& [lo, hi] : ranges) {
      if (budget_exhausted()) break;
      std::vector<OrderCommand> comp;
      comp.reserve(total - (hi - lo));
      comp.insert(comp.end(), current.begin(), current.begin() + static_cast<std::ptrdiff_t>(lo));
      comp.insert(comp.end(), current.begin() + static_cast<std::ptrdiff_t>(hi), current.end());
      if (test_vec(comp)) {
        current = std::move(comp);
        n = std::max<size_t>(n - 1, 2);
        reduced = true;
        break;
      }
    }
    if (reduced) {
      continue;
    }

    if (n >= total) {
      break;
    }
    n = std::min(total, n * 2);
  }

  for (size_t i = 0; i < current.size(); ++i) {
    current[i].input_pos = static_cast<uint64_t>(i + 1);
  }
  out.reduced_commands = std::move(current);
  out.final_command_count = out.reduced_commands.size();
  out.elapsed_ms = std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - t0)
                       .count();
  return out;
}

ReductionComparisonReport CompareReducers(const std::vector<OrderCommand>& original_commands,
                                          const ExecutionRecord& baseline_record,
                                          const FailureSignature& target_signature,
                                          const ReductionEvalFn& eval_fn,
                                          const ReductionBudget& budget,
                                          const std::vector<uint64_t>& checkpoint_positions,
                                          const std::vector<uint64_t>& restore_positions) {
  ReductionComparisonReport report;
  report.target_signature = target_signature;
  report.budget = budget;
  report.dag_outcome = PreservingReducer::Reduce(
      original_commands,
      baseline_record,
      target_signature,
      eval_fn,
      budget,
      checkpoint_positions,
      restore_positions);
  report.ddmin_outcome = DdminBaseline::Reduce(
      original_commands, target_signature, eval_fn, budget);
  return report;
}

TriadVerificationResult VerifyRegressionTriad(
    const std::vector<OrderCommand>& reduced_commands,
    const std::vector<OrderCommand>& original_commands,
    const std::vector<OrderCommand>& healthy_control_commands,
    const ReductionEvalFn& fixed_eval_fn) {
  TriadVerificationResult res;
  auto check_clean_pass = [&](const std::vector<OrderCommand>& cmds) -> bool {
    const auto rep = fixed_eval_fn(cmds);
    return rep.has_value() &&
           rep->attribution_status == AttributionStatus::ComparableMatch &&
           rep->baseline_violations.empty() &&
           rep->candidate_violations.empty();
  };
  res.reduced_case_passed = check_clean_pass(reduced_commands);
  res.original_case_passed = check_clean_pass(original_commands);
  res.healthy_control_passed = check_clean_pass(healthy_control_commands);
  return res;
}

} // namespace replaydelta::core::analysis
