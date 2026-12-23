#pragma once

#include "replaydelta/core/model/types.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace replaydelta::core::analysis {

// Anchors reduction strictly on stable business identity (order_id, biz_seq)
// and failure class — NEVER on shifting input_pos indices.
struct FailureSignature {
  AttributionStatus attribution_status{AttributionStatus::ComparableDivergence};
  std::optional<InvariantViolationKind> violation_kind;
  std::optional<RunSide> violation_side;
  std::string anchor_order_id;
  uint64_t anchor_biz_seq{0};
  std::string diff_field_name;
  bool require_final_convergence{false};
  bool allow_rejections{false};

  static std::optional<FailureSignature> ExtractFromReport(
      const ReportModel& report,
      bool require_final_convergence = false);

  bool Matches(const ReportModel& report, bool* out_drifted = nullptr) const;
};

struct DependencyEdge {
  size_t from_index{0}; // strictly < to_index (single-source strict partial order -> acyclic DAG)
  size_t to_index{0};
  std::string kind;     // "new_to_cancel" | "maker_to_taker" | "checkpoint_active_subset"
};

struct DependencyDag {
  size_t node_count{0};
  std::vector<DependencyEdge> edges;
  std::vector<std::vector<size_t>> parents;
  std::vector<std::vector<size_t>> children;

  bool IsStrictlyAcyclic() const;
  std::vector<size_t> AncestorClosure(const std::vector<size_t>& seeds) const;
  std::vector<size_t> DescendantClosure(const std::vector<size_t>& seeds) const;
};

struct ReductionBudget {
  size_t max_reruns{200};
  int64_t time_budget_ms{10000};
};

// Callback executed for each candidate reduced command sequence.
// Returns std::nullopt if the sequence fails canonical input validation.
using ReductionEvalFn =
    std::function<std::optional<ReportModel>(const std::vector<OrderCommand>&)>;

struct ReductionOutcome {
  std::string algorithm_name;
  bool succeeded{false};
  bool preserved_signature{false};
  size_t original_command_count{0};
  size_t final_command_count{0};
  size_t reruns{0};
  size_t drift_rejections{0};
  size_t skipped_invalid_trials{0};
  double elapsed_ms{0.0};
  std::vector<OrderCommand> reduced_commands;
};

struct ReductionComparisonReport {
  FailureSignature target_signature;
  ReductionBudget budget;
  ReductionOutcome dag_outcome;
  ReductionOutcome ddmin_outcome;
};

struct TriadVerificationResult {
  bool reduced_case_passed{false};
  bool original_case_passed{false};
  bool healthy_control_passed{false};
  bool all_passed() const noexcept {
    return reduced_case_passed && original_case_passed && healthy_control_passed;
  }
};

class DependencyDagBuilder {
public:
  // Builds a single-source strict partial-order DAG from baseline execution events.
  // For checkpoint/restore pairs, links ONLY orders active at checkpoint_pos (refined subset).
  static DependencyDag Build(
      const ExecutionRecord& baseline_record,
      const std::vector<uint64_t>& checkpoint_positions = {},
      const std::vector<uint64_t>& restore_positions = {});
};

class PreservingReducer {
public:
  static ReductionOutcome Reduce(
      const std::vector<OrderCommand>& original_commands,
      const ExecutionRecord& baseline_record,
      const FailureSignature& target_signature,
      const ReductionEvalFn& eval_fn,
      const ReductionBudget& budget = {},
      const std::vector<uint64_t>& checkpoint_positions = {},
      const std::vector<uint64_t>& restore_positions = {});
};

class DdminBaseline {
public:
  // Classic Zeller ddmin using the EXACT same FailureSignature anti-drift predicate & budget.
  static ReductionOutcome Reduce(
      const std::vector<OrderCommand>& original_commands,
      const FailureSignature& target_signature,
      const ReductionEvalFn& eval_fn,
      const ReductionBudget& budget = {});
};

ReductionComparisonReport CompareReducers(
    const std::vector<OrderCommand>& original_commands,
    const ExecutionRecord& baseline_record,
    const FailureSignature& target_signature,
    const ReductionEvalFn& eval_fn,
    const ReductionBudget& budget = {},
    const std::vector<uint64_t>& checkpoint_positions = {},
    const std::vector<uint64_t>& restore_positions = {});

TriadVerificationResult VerifyRegressionTriad(
    const std::vector<OrderCommand>& reduced_commands,
    const std::vector<OrderCommand>& original_commands,
    const std::vector<OrderCommand>& healthy_control_commands,
    const ReductionEvalFn& fixed_eval_fn);

} // namespace replaydelta::core::analysis
