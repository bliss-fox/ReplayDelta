#pragma once

#include "replaydelta/core/model/types.hpp"

#include <vector>

namespace replaydelta::core {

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

} // namespace replaydelta::core
