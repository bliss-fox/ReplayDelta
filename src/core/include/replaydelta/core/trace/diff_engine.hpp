#pragma once

#include "replaydelta/core/report/diff_report.hpp"
#include "replaydelta/core/trace/rule_engine.hpp"
#include "replaydelta/core/trace/trace_record.hpp"

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace replaydelta::core {

struct DiffConfig {
  std::optional<std::string> key_field;              // Empty => positional alignment.
  std::optional<std::string> abs_tol;                // Global absolute tolerance (decimal string).
  std::optional<std::string> rel_tol;                // Global relative tolerance (decimal string).
  std::map<std::string, std::string> field_abs_tols; // Per-field absolute tolerance overrides.
  std::map<std::string, std::string> field_rel_tols; // Per-field relative tolerance overrides.
  std::vector<std::string> ignore_fields;            // Dotted paths to ignore.
  std::vector<std::string> input_fields;             // Explicit input paths (else auto-detect "input").
  bool require_end_marker{false};                    // Require {"_end":true} on both sides.
  size_t chunk_size{0};                              // >0 enables per-chunk SHA-256 localization.
  size_t max_records_in_report{500};                 // Cap detailed rows in report while preserving totals.
  std::string rules_sha256;                          // Digest of the exact bytes loaded by the CLI.
};

class DiffEngine {
public:
  // Validates tolerances and compares baseline vs candidate streams, plus independent rule evaluation.
  // Returns false only on invalid configuration (sets error); comparison verdicts are encoded in out_report.
  static bool Compare(const TraceStream& baseline,
                      const TraceStream& candidate,
                      const DiffConfig& config,
                      const std::vector<RuleSpec>& rules,
                      DiffReport& out_report,
                      std::string& error);
};

} // namespace replaydelta::core
