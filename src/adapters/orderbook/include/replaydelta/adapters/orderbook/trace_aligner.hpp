#pragma once

#include "replaydelta/adapters/orderbook/types.hpp"

#include <cstdint>
#include <vector>

namespace replaydelta::adapters::orderbook {

struct AlignmentResult {
  uint64_t observed_prefix_start{0};
  uint64_t observed_prefix_end{0};
  std::vector<AlignedSlot> aligned_slots;
  std::vector<UnknownSpan> unknown_intervals;
  std::vector<UnknownSpan> baseline_unknown_spans;
  std::vector<UnknownSpan> candidate_unknown_spans;
};

class TraceAligner {
public:
  static bool CommandsLogicallyEqual(const OrderCommand& a, const OrderCommand& b);
  static bool EventsLogicallyEqual(const TraceEvent& a, const TraceEvent& b);

  AlignmentResult Align(const ExecutionRecord& baseline,
                        const ExecutionRecord& candidate) const;
};

} // namespace replaydelta::adapters::orderbook
