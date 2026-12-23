#pragma once

#include "replaydelta/core/model/types.hpp"

#include <vector>

namespace replaydelta::core {

struct InvariantEvaluationResult {
  std::vector<OrderAccounting> order_accountings;
  std::vector<InvariantViolation> violations;
};

class IInvariantEvaluator {
public:
  virtual ~IInvariantEvaluator() = default;
  virtual InvariantEvaluationResult Evaluate(
      const ExecutionRecord& record,
      const std::vector<UnknownSpan>& side_unknown_spans) const = 0;
};

} // namespace replaydelta::core
