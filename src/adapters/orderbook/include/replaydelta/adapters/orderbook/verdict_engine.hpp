#pragma once

#include "replaydelta/adapters/orderbook/interfaces.hpp"
#include "replaydelta/adapters/orderbook/types.hpp"

#include <optional>
#include <string>
#include <vector>

namespace replaydelta::adapters::orderbook {

struct VerdictContext {
  std::string baseline_exec_path;
  std::string candidate_exec_path;
  std::vector<RepeatabilityConflict> repeatability_conflicts;
};

class VerdictEngine {
public:
  static bool ValidateExecutionRecordsMatchManifest(
      const CaseManifest& manifest,
      const ExecutionRecord& baseline,
      const ExecutionRecord& candidate,
      std::string& error,
      bool require_non_empty_identity = false);

  static std::optional<RepeatabilityConflict> CompareExecutionRecordsForRepeatability(
      RunSide side,
      const ExecutionRecord& run1,
      const ExecutionRecord& run2,
      const std::string& run1_path = {},
      const std::string& run2_path = {});

  ReportModel Evaluate(const CaseManifest& manifest,
                       const ExecutionRecord& baseline,
                       const ExecutionRecord& candidate,
                       const IInvariantEvaluator& invariant_evaluator,
                       const VerdictContext& context = {}) const;
};

} // namespace replaydelta::adapters::orderbook
