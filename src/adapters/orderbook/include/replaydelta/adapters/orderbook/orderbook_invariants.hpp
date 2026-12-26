#pragma once

#include "replaydelta/adapters/orderbook/interfaces.hpp"

#include <vector>

namespace replaydelta::adapters::orderbook {

class OrderBookInvariantsEvaluator final : public IInvariantEvaluator {
public:
  InvariantEvaluationResult Evaluate(
      const ExecutionRecord& record,
      const std::vector<UnknownSpan>& side_unknown_spans) const override;
};

} // namespace replaydelta::adapters::orderbook
