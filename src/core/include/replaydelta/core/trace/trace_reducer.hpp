#pragma once

#include "replaydelta/core/trace/trace_record.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace replaydelta::core {

struct TraceReduceConfig {
  // Optional dotted field path (e.g. "order_id" or "entity_id").
  // Records sharing the same non-empty key value are treated as one atomic dependency group.
  std::optional<std::string> dep_key_field;
  size_t max_evaluations{500};
};

struct TraceReduceResult {
  bool reproduced_original{false};
  bool reduced_verified{false};
  size_t original_record_count{0};
  size_t reduced_record_count{0};
  size_t evaluations{0};
  std::vector<TraceRecord> reduced_records;
  std::vector<uint64_t> kept_original_lines;
  std::string error_message;
};

// Dependency-aware ddmin reducer over arbitrary TraceRecord sequences.
// `reproduces_fn` returns true when a candidate sub-trace reproduces the target divergence/violation.
class TraceReducer {
public:
  using Predicate = std::function<bool(const std::vector<TraceRecord>& candidate_records)>;

  static TraceReduceResult Reduce(const std::vector<TraceRecord>& original_records,
                                  const TraceReduceConfig& config,
                                  const Predicate& reproduces_fn);
};

} // namespace replaydelta::core
