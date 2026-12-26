#pragma once

#include "replaydelta/adapters/orderbook/interfaces.hpp"
#include "replaydelta/adapters/orderbook/types.hpp"

#include <string>

namespace replaydelta::adapters::orderbook {

class VerdictEngine {
public:
  static bool ValidateExecutionRecordsMatchManifest(
      const CaseManifest& manifest,
      const ExecutionRecord& baseline,
      const ExecutionRecord& candidate,
      std::string& error,
      bool require_non_empty_identity = false);

  ReportModel Evaluate(const CaseManifest& manifest,
                       const ExecutionRecord& baseline,
                       const ExecutionRecord& candidate,
                       const IInvariantEvaluator& invariant_evaluator) const;
};

} // namespace replaydelta::adapters::orderbook
