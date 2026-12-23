#pragma once

#include "replaydelta/core/interfaces/i_invariant_evaluator.hpp"

#include <vector>

namespace replaydelta::adapters::orderbook {

class OrderBookInvariantsEvaluator final : public replaydelta::core::IInvariantEvaluator {
public:
  replaydelta::core::InvariantEvaluationResult Evaluate(
      const replaydelta::core::ExecutionRecord& record,
      const std::vector<replaydelta::core::UnknownSpan>& side_unknown_spans) const override;
};

} // namespace replaydelta::adapters::orderbook
