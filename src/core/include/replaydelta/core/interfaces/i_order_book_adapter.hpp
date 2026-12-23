#pragma once

#include "replaydelta/core/model/types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace replaydelta::core {

struct OrderBookStepResult {
  CommandEndStatus end_status{CommandEndStatus::Completed};
  std::vector<TraceEvent> events;
  std::string diagnostic;

  bool operator==(const OrderBookStepResult&) const = default;
};

class IOrderBookAdapter {
public:
  virtual ~IOrderBookAdapter() = default;
  virtual std::string EngineId() const = 0;
  virtual OrderBookStepResult ApplyCommand(const OrderCommand& cmd, RunSide run_side) = 0;
  virtual StateSample CaptureStateSample(SamplePoint point,
                                         uint64_t after_input_pos,
                                         VisibilityScope requested_scope) const = 0;
};

} // namespace replaydelta::core
